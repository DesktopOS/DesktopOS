/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The chipset's own registers
 *   Desktop Kernel Core Component
 **********************************************************/
#include "chipset.h"

#include <algorithm>
#include <arch/port.h>
#include <cstdio>
#include <kernel/kernel.h>
#include <kernel/memory.h>

// The chipset registers the kernel needs before any driver runs: the watchdog's (watchdog.cpp), and
// on AMD's FCH the record of why the machine last reset and whether a restart keeps memory powered,
// which the kept log depends on (kernel/boot.md#the-kept-log).
namespace desktop::kernel::chipset {
namespace {

constexpr uint16_t kConfigAddress = 0xcf8;
constexpr uint16_t kConfigData = 0xcfc;

// The FCH's SMBus function at 00:14.0, which identifies it: revision 0x51 and later is Zen's, with
// its registers in the ACPI MMIO block.
constexpr unsigned kSmbusDevice = 0x14;
constexpr uint32_t kFchSmbus = 0x790b1022;
constexpr uint32_t kFchMinimumRevision = 0x51;
constexpr physaddr_t kFchAcpiMmioBase = 0xfed80000;

// PMx10, the reset configuration. With TOGGLE_ALL_PWR_GOOD set, a reset through port 0xcf9 drops
// every power-good signal, which powers memory off as a cold start does; clear, the same write
// resets the processor and chipset and leaves memory refreshing.
constexpr size_t kFchResetConfig = 0x10;
constexpr uint8_t kFchToggleAllPowerGood = 1u << 1;

// PMxC0, why the machine last reset: a bit per cause, cleared by writing it back. Some causes are
// never cleared by hardware, so the kernel clears them all at boot and the next boot reads only
// what happened since.
constexpr size_t kFchResetStatus = 0xc0;

// The causes AMD's FCH records, by bit, as Linux and coreboot name them. Null for bits with no
// known meaning, which are shown only in the status word.
constexpr const char *kResetCauses[32] = {
    "the thermal trip pin",
    "the power button held for four seconds",
    "the shutdown pin",
    "a thermal trip from the temperature sensor",
    "a remote power-off command",
    "the fan shutting down",
    nullptr,
    nullptr,
    nullptr,
    "the processor's internal thermal limit",
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    "the system reset pin",
    "a PCI reset from software",
    "software writing 4 to port 0xcf9",
    "software writing 6 to port 0xcf9",
    "software writing 0xe to port 0xcf9",
    "a power state transition",
    "the keyboard controller's reset pin",
    "a processor shutdown, such as a triple fault",
    "the failed-boot timer",
    "the watchdog timer",
    "a remote reset command",
    "a sync flood after an uncorrected error",
    "a hang",
    "a failed warm reset handshake with the SMU",
    "a parity error",
    "a sync flood from software",
};

bool Probed = false;
volatile uint8_t *AcpiMmio = nullptr;

void reportFchReset(volatile uint8_t *pm) {
  auto *statusRegister = reinterpret_cast<volatile uint32_t *>(pm + kFchResetStatus);
  uint32_t status = *statusRegister;

  // All bits set is what a read the FCH does not answer returns.
  if (status == ~uint32_t{0}) {
    return;
  }
  *statusRegister = status;

  char causes[512] = {};
  size_t used = 0;
  for (unsigned bit = 0; bit < 32; ++bit) {
    if (!(status & (1u << bit)) || !kResetCauses[bit] || (used >= sizeof(causes))) {
      continue;
    }

    auto length =
        snprintf(causes + used, sizeof(causes) - used, "%s%s", used ? ", " : "", kResetCauses[bit]);
    used += std::min<size_t>(static_cast<size_t>(std::max(length, 0)), sizeof(causes) - used);
  }

  printf("Last reset: %s (FCH reset status %08x).\n", used ? causes : "no known cause", status);
}

// Linux and Windows both restart through the FADT's reset register, usually the same port 0xcf9
// write, and firmware that sets this makes every restart a power cycle. Clearing it lets the
// kept log survive a restart.
void keepMemoryThroughRestarts(volatile uint8_t *pm) {
  auto config = pm[kFchResetConfig];
  if (config & kFchToggleAllPowerGood) {
    pm[kFchResetConfig] = static_cast<uint8_t>(config & ~kFchToggleAllPowerGood);
    printf("Restart: the FCH was set to power memory off on a restart; now it keeps it on (reset "
           "configuration %02x).\n",
           config);
  } else {
    printf("Restart: the FCH keeps memory powered on a restart (reset configuration %02x).\n",
           config);
  }
}
} // namespace

uint32_t configRead(unsigned device, unsigned function, unsigned offset) {
  writePort32(kConfigAddress, 0x80000000u | (device << 11) | (function << 8) | (offset & 0xfc));
  return readPort32(kConfigData);
}

void configWrite(unsigned device, unsigned function, unsigned offset, uint32_t value) {
  writePort32(kConfigAddress, 0x80000000u | (device << 11) | (function << 8) | (offset & 0xfc));
  writePort32(kConfigData, value);
}

volatile uint8_t *fchAcpiMmio() {
  if (!Probed) {
    Probed = true;
    if ((configRead(kSmbusDevice, 0, 0) == kFchSmbus) &&
        ((configRead(kSmbusDevice, 0, 8) & 0xff) >= kFchMinimumRevision)) {
      AcpiMmio = static_cast<volatile uint8_t *>(mapIoSpace(kFchAcpiMmioBase, kPageSize,
                                                            MemoryPermissions::kReadWrite,
                                                            MemoryCache::kStrongUncacheable));
    }
  }

  return AcpiMmio;
}

void initializeChipset() {
  if (auto *acpi = fchAcpiMmio()) {
    reportFchReset(acpi + kFchPmOffset);
    keepMemoryThroughRestarts(acpi + kFchPmOffset);
  }
}
} // namespace desktop::kernel::chipset
