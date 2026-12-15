/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guest processor identity test
 *   Desktop VM Manager
 **********************************************************/
// identity.h on the build machine, with hosts this machine is not.
#include "identity.h"

#include <cstdio>

namespace desktop::vms::worker {
namespace {
using Leaf = Identity::Leaf;

int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

// An Intel host with every feature there is, seen from one kind of processor and from another,
// which has its own APIC ID, smaller caches and no third level.
Leaf intel(uint32_t leaf, uint32_t subleaf, bool little) {
  constexpr uint32_t kAll = ~0u;
  switch (leaf) {
  case 0:
    return {0x23, 0x756e6547, 0x6c65746e, 0x49656e69};
  case 1:
    return {0xb06e0, little ? 0x12100800u : 0x02100800u, kAll, kAll};
  case 2:
    return {0x00feff01, 0xf0, 0, 0};
  case 4:
    switch (subleaf) {
    case 0:
      return {little ? 0x1c000121u : 0x1c004121u, little ? 0x01c0003fu : 0x02c0003fu, 63, 0};
    case 1:
      return {little ? 0x1c000122u : 0x1c004122u, 0x01c0003f, 127, 0};
    case 2:
      return {little ? 0x1c00c143u : 0x1c004143u, 0x03c0003f, 2047, 0};
    case 3:
      return little ? Leaf{} : Leaf{0x1c03c163, 0x02c0003f, 8191, 4};
    }
    return {};
  case 7:
    return (subleaf < 2) ? Leaf{subleaf ? kAll : 2, kAll, kAll, kAll} : Leaf{};
  case 0xd:
    return (subleaf == 2) ? Leaf{256, 576, 0, 0} : Leaf{kAll, 1088, 1088, 0};
  case 0x80000000:
    return {0x80000008, 0, 0, 0};
  case 0x80000001:
    return {0, 0, kAll, kAll};
  case 0x80000006:
    return {0, 0, little ? 0x08008040u : 0x05007040u, 0};
  case 0x80000008:
    return {0x302e, kAll, kAll, kAll};
  }
  return {kAll, kAll, kAll, kAll};
}
Leaf big(uint32_t leaf, uint32_t subleaf) { return intel(leaf, subleaf, false); }
Leaf little(uint32_t leaf, uint32_t subleaf) { return intel(leaf, subleaf, true); }

// One without PCIDs.
Leaf older(uint32_t leaf, uint32_t subleaf) {
  auto answer = big(leaf, subleaf);
  if (leaf == 1) {
    answer.ecx &= ~(1u << 17);
  }
  return answer;
}

uint32_t sharing(const Leaf &cache) { return (cache.eax >> 14) & 0xfff; }
uint32_t cores(const Leaf &cache) { return cache.eax >> 26; }

void places() {
  Identity identity(big, 6);
  auto first = identity.answer(1, 0, {.number = 5});
  check("leaf 1 has the processor's number and the IDs a package has",
        (first.ebx >> 16) == ((5 << 8) | 8));
  check("leaf 1 keeps the bytes clflush flushes", (first.ebx & 0xffff) == 0x800);

  auto threads = identity.answer(0xb, 0, {.number = 5});
  check("a core has one thread", threads == Leaf{0, 1, 0x100, 5});
  auto package = identity.answer(0xb, 1, {.number = 5});
  check("the package has the guest's processors", package == Leaf{3, 6, 0x201, 5});
  check("there is no level above", identity.answer(0xb, 2, {.number = 5}) == Leaf{0, 0, 2, 5});
  check("AMD's leaf counts the same", identity.answer(0x80000008, 0, {}).ecx == ((3 << 12) | 5));
}

void caches() {
  Identity identity(big, 6);
  for (uint32_t index = 0; index < 4; ++index) {
    auto cache = identity.answer(4, index, {});
    auto host = big(4, index);
    check("a cache has the host's type, level and size",
          ((cache.eax & 0x3fff) == (host.eax & 0x3fff)) && (cache.ebx == host.ebx) &&
              (cache.ecx == host.ecx) && (cache.edx == host.edx));
    check("only the last level is shared", sharing(cache) == ((index == 3) ? 7 : 0));
    check("the package has room for the guest's processors", cores(cache) == 7);
  }
  check("the caches end", identity.answer(4, 4, {}) == Leaf{});

  Identity other(little, 6);
  check("the last level is shared without a third", sharing(other.answer(4, 2, {})) == 7);
  Identity most(big, 64);
  check("64 processors fit",
        (sharing(most.answer(4, 3, {})) == 63) && (cores(most.answer(4, 3, {})) == 63));
}

void features() {
  Identity identity(big, 4);
  auto first = identity.answer(1, 0, {});
  constexpr uint32_t kMonitor = 1u << 3;
  constexpr uint32_t kVmx = 1u << 5;
  constexpr uint32_t kPcid = 1u << 17;
  constexpr uint32_t kOsXsave = 1u << 27;
  check("what the kernel does not switch is left out", !(first.ecx & (kMonitor | kVmx)));
  check("PCIDs are passed on", first.ecx & kPcid);
  check("osxsave is the asking processor's",
        !(first.ecx & kOsXsave) &&
            (identity.answer(1, 0, {.extendedStates = true}).ecx & kOsXsave));

  auto seventh = identity.answer(7, 0, {});
  constexpr uint32_t kProtectionKeys = 1u << 3;
  constexpr uint32_t kAvx512 = 1u << 16;
  constexpr uint32_t kCapabilities = 1u << 29;
  check("leaf 7 has one more subleaf", seventh.eax == 1);
  check("no feature that needs more state, or a register the guest does not have",
        !(seventh.ebx & kAvx512) && !(seventh.ecx & kProtectionKeys) &&
            !(seventh.edx & kCapabilities));
  check("the states' size is the asking processor's",
        (identity.answer(0xd, 0, {.states = 3}).ebx == 576) &&
            (identity.answer(0xd, 0, {.states = 7}).ebx == 832));
  check("a leaf past the last is zero", identity.answer(0x1f, 0, {}) == Leaf{});
  check("so is a hypervisor's after KVM's", identity.answer(0x40000002, 0, {}) == Leaf{});

  auto shared = identity.answer(0x40000001, 0, {}).eax;
  constexpr uint32_t kClocks = (1u << 0) | (1u << 3) | (1u << 24);
  constexpr uint32_t kFlush = 1u << 9;
  constexpr uint32_t kStealTime = 1u << 5;
  check("KVM's clock is left out", !(shared & kClocks));
  check("a flush that a steal time record puts off has one",
        (shared & kFlush) && (shared & kStealTime));
}

void saving() {
  Identity one(big, 6), two(little, 6), three(older, 6);
  check("a hybrid host is one host", one.features() == two.features());
  check("a host without a feature is another", one.features() != three.features());

  Saved saved;
  one.save(saved);
  Loaded loaded(saved.record());
  check("the answers load", two.load(loaded) && loaded.finished());
  check("a saved guest's caches stay as they were", two.answer(4, 3, {}) == one.answer(4, 3, {}));
  Loaded cut(saved.record().substr(0, saved.record().size() - 1));
  check("a record cut short does not", !two.load(cut));
}
} // namespace
} // namespace desktop::vms::worker

int main() {
  using namespace desktop::vms::worker;
  places();
  caches();
  features();
  saving();
  if (!failures) {
    std::printf("All guest identity checks passed.\n");
  }
  return failures ? 1 : 0;
}
