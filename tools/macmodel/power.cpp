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
#include "storage.h"

namespace desktop::macmodel {
namespace {
Lock PowerLock;

struct Domain {
  uint64_t address;

  // A bit for each domain this one needs.
  uint32_t parents;
  bool on;
};

// Those the tree says are always on and the displays', and the rest off, as firmware may leave
// them.
Domain Domains[kDomainCount] = {
    {0x28e0801d8, 0, true},
    {0x28e580148, 1u << kAfi, true},
    {0x28e580150, 1u << kIoa, true},
    {0x28e580158, 1u << kLs, true},
    {0x28e580160, 1u << kLs, true},
    {0x28e580180, 1u << kLw1, false},
    {0x28e5801e8, 1u << kSio, false},
    {0x28e580208, 1u << kSpiP, false},
    {0x28e080118, 0, true},
    {0x28e080120, (1u << kPms) | (1u << kSio), false},
    {0x292280080, 0, true},
    {0x28e080140, 0, false},
    {0x28e080148, 1u << kPcieReference, false},
    {0x28e5803b8, 1u << kLw0, false},
    {0x28e0802e8, (1u << kPcieStorage) | (1u << kSsd), false},
    {0x28e0802f0, (1u << kPcieStorage) | (1u << kSsd), false},
    {0x28e080220, 0, true},
    {0x28e080138, 0, false},
    {0x28e080150, 1u << kPcieDeviceReference, false},
    {0x28e080320, (1u << kPcieFabric) | (1u << kPcieDevices), false},
    {0x28e5801a8, 1u << kSio, false},
    {0x28e080238, 0, false},
    {0x292280088, 0, true},
    {0x2922800d0, (1u << kPort0Always) | (1u << kPort0Common), false},
    {0x28e580328, 1u << kLw0, true},
    {0x28e580350, 1u << kDisplayFrontEnd, true},
    {0x28e080300, 0, true},
    {0x2922800a0, 0, true},
    {0x2922800e8, (1u << kPort3Always) | (1u << kPort3Common), false},
    {0x28e080258, 1u << kAfi, true},
    {0x28e080280, 1u << kPortDisplayFrontEnd, true},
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
  return domainAt(address)->on ? kPowerOn | (kPowerOn << 4) : 0;
}

void writeDomain(uint64_t address, uint32_t value) {
  constexpr uint32_t kAutomatic = 1u << 28;
  auto resets = false;
  {
    Region region(PowerLock);
    auto &domain = *domainAt(address);
    if (((value & kPowerOn) != kPowerOn) || (value & kAutomatic)) {
      fail("a power domain turned off, at", address);
    }
    for (unsigned parent = 0; parent < kDomainCount; ++parent) {
      if ((domain.parents & (1u << parent)) && !Domains[parent].on) {
        fail("a power domain turned on before one it needs, at", address);
      }
    }

    // Only the SSD is reset, and only while nothing can reach it.
    resets = value & kReset;
    if ((value & (kReset | kDisabled)) && ((&domain != &Domains[kSsd]) || !domain.on)) {
      fail("a device reset that is not to be, at", address);
    }
    if (resets && !(value & kDisabled)) {
      fail("a device reset while it can be reached, at", address);
    }
    domain.on = true;
  }
  if (resets) {
    resetStorage();
  }
}

void needPower(DomainName domain, uint64_t address) {
  if (!__atomic_load_n(&Domains[domain].on, __ATOMIC_ACQUIRE)) {
    fail("a device used without its power domain, at", address);
  }
}
} // namespace desktop::macmodel
