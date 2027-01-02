/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: power domains
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// The power domains of what is modeled, and those they need. tools/macmodel.py has them in the
// tree.
namespace desktop::macmodel {
enum DomainName : unsigned {
  kAfi,
  kIoa,
  kLs,
  kLw0,
  kLw1,
  kSio,
  kSpiP,
  kSpi3,
  kPms,
  kGpio,
  kNubGpio,
  kPcieReference,
  kPcieStorage,
  kSsd,
  kSsdLink0,
  kSsdLink1,
  kPcieFabric,
  kPcieDeviceReference,
  kPcieDevices,
  kPcieSystem,
  kI2c0,
  kPort0Common,
  kPort0Always,
  kPort0,
  kDisplayFrontEnd,
  kDisplay,
  kPort3Common,
  kPort3Always,
  kPort3,
  kPortDisplayFrontEnd,
  kPortDisplay,
  kUart,
  kAudio,
  kAudioDma,
  kAudioPort0,
  kAudioPort1,
  kAudioPort2,
  kAudioPort3,
  kSioProcessor,
  kI2c2,
  kI2c1,
  kI2c3,
  kDomainCount
};

// Whether a register is a domain's. Reading and writing one take turns with every other device that
// has a domain only as far as each access does.
bool isDomain(uint64_t address);
uint32_t readDomain(uint64_t address);
void writeDomain(uint64_t address, uint32_t value);

// Stops the run unless the domain is on. On the Mac an access to a device without power is an error
// the processor cannot return from.
void needPower(DomainName domain, uint64_t address);
} // namespace desktop::macmodel
