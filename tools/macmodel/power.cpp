/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: power domains
 *   Desktop Tools
 **********************************************************/
#include "power.h"

#include "monitor.h"
#include "sound.h"
#include "storage.h"

namespace desktop::macmodel {
namespace {
Lock PowerLock;

struct Domain {
  uint64_t address;

  // A bit for each domain this one needs.
  uint64_t parents;
  bool on;

  // Whether it is only on as far as it can be until a clock from outside it runs, which here is
  // always.
  bool clocked = false;
};

// Those the tree says are always on and the displays', and the rest off, as firmware may leave
// them.
Domain Domains[kDomainCount] = {
    {0x28e0801d8, 0, true},
    {0x28e580148, uint64_t{1} << kAfi, true},
    {0x28e580150, uint64_t{1} << kIoa, true},
    {0x28e580158, uint64_t{1} << kLs, true},
    {0x28e580160, uint64_t{1} << kLs, true},
    {0x28e580180, uint64_t{1} << kLw1, false},
    {0x28e5801e8, uint64_t{1} << kSio, false},
    {0x28e580208, uint64_t{1} << kSpiP, false},
    {0x28e080118, 0, true},
    {0x28e080120, (uint64_t{1} << kPms) | (uint64_t{1} << kSio), false},
    {0x292280080, 0, true},
    {0x28e080140, 0, false},
    {0x28e080148, uint64_t{1} << kPcieReference, false},
    {0x28e5803b8, uint64_t{1} << kLw0, false},
    {0x28e0802e8, (uint64_t{1} << kPcieStorage) | (uint64_t{1} << kSsd), false},
    {0x28e0802f0, (uint64_t{1} << kPcieStorage) | (uint64_t{1} << kSsd), false},
    {0x28e080220, 0, true},
    {0x28e080138, 0, false},
    {0x28e080150, uint64_t{1} << kPcieDeviceReference, false},
    {0x28e080320, (uint64_t{1} << kPcieFabric) | (uint64_t{1} << kPcieDevices), false},
    {0x28e5801a8, uint64_t{1} << kSio, false},
    {0x28e080238, 0, false},
    {0x292280088, 0, true},
    {0x2922800d0, (uint64_t{1} << kPort0Always) | (uint64_t{1} << kPort0Common), false},
    {0x28e580328, uint64_t{1} << kLw0, true},
    {0x28e580350, uint64_t{1} << kDisplayFrontEnd, true},
    {0x28e080300, 0, true},
    {0x2922800a0, 0, true},
    {0x2922800e8, (uint64_t{1} << kPort3Always) | (uint64_t{1} << kPort3Common), false},
    {0x28e080258, uint64_t{1} << kAfi, true},
    {0x28e080280, uint64_t{1} << kPortDisplayFrontEnd, true},
    {0x28e580230, uint64_t{1} << kSio, false},
    {0x28e580278, uint64_t{1} << kSio, false},
    {0x28e580280, (uint64_t{1} << kAudio) | (uint64_t{1} << kSio), false},
    {0x28e580288, (uint64_t{1} << kAudio) | (uint64_t{1} << kAudioDma), false, true},
    {0x28e580290, (uint64_t{1} << kAudio) | (uint64_t{1} << kAudioDma), false, true},
    {0x28e580298, (uint64_t{1} << kAudio) | (uint64_t{1} << kAudioDma), false, true},
    {0x28e5802a0, (uint64_t{1} << kAudio) | (uint64_t{1} << kAudioDma), false, true},
    {0x28e580188,
     (uint64_t{1} << kSio) | (uint64_t{1} << kUart) | (uint64_t{1} << kSpiP) |
         (uint64_t{1} << kAudio),
     false},
    {0x28e5801b8, uint64_t{1} << kSio, false},
    {0x28e5801b0, uint64_t{1} << kSio, false},
    {0x28e5801c0, uint64_t{1} << kSio, false},
};

constexpr uint32_t kPowerOn = 0xf;
constexpr uint32_t kDisabled = 1u << 10;
constexpr uint32_t kReset = 1u << 31;

Domain *domainAt(uint64_t address) {
  for (auto &domain : Domains) {
    if (domain.address == address) {
      return &domain;
    }
  }
  return nullptr;
}
} // namespace

bool isDomain(uint64_t address) { return domainAt(address); }

uint32_t readDomain(uint64_t address) {
  Region region(PowerLock);
  constexpr uint32_t kWithoutClock = 4;
  const auto &domain = *domainAt(address);
  return domain.on ? kPowerOn | ((domain.clocked ? kWithoutClock : kPowerOn) << 4) : 0;
}

void writeDomain(uint64_t address, uint32_t value) {
  constexpr uint32_t kAutomatic = 1u << 28;
  auto resets = false;
  auto sound = false;
  {
    Region region(PowerLock);
    auto &domain = *domainAt(address);
    if (((value & kPowerOn) != kPowerOn) || (value & kAutomatic)) {
      fail("a power domain turned off, at", address);
    }
    for (unsigned parent = 0; parent < kDomainCount; ++parent) {
      if ((domain.parents & (uint64_t{1} << parent)) && !Domains[parent].on) {
        fail("a power domain turned on before one it needs, at", address);
      }
    }

    // Only the SSD and the sound ports are reset, and only while nothing can reach them.
    resets = value & kReset;
    sound = &domain == &Domains[kAudio];
    if ((value & (kReset | kDisabled)) && ((!sound && (&domain != &Domains[kSsd])) || !domain.on)) {
      fail("a device reset that is not to be, at", address);
    }
    if (resets && !(value & kDisabled)) {
      fail("a device reset while it can be reached, at", address);
    }
    domain.on = true;
  }
  if (resets) {
    sound ? resetSound() : resetStorage();
  }
}

void needPower(DomainName domain, uint64_t address) {
  if (!__atomic_load_n(&Domains[domain].on, __ATOMIC_ACQUIRE)) {
    fail("a device used without its power domain, at", address);
  }
}
} // namespace desktop::macmodel
