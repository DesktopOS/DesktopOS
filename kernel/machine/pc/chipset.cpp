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
#include <machine/firmware_tables.h>

// The chipset registers the kernel needs before any driver runs: the watchdog's (watchdog.cpp), and
// on AMD's FCH the record of why the machine last reset, which says what ended the last boot when
// its log did not survive (kernel/watchdog.md#why-the-machine-last-reset). Other machines' firmware
// may say the same in an ACPI table.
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

// The reasons and sources ACPI's reset reason record gives (ACPI 6.5, 5.2.31.5).
const char *nameOfReason(uint8_t reason) {
  switch (reason) {
  case 1:
    return "a cold boot";
  case 2:
    return "a cold reset";
  case 3:
    return "a warm reset";
  case 4:
    return "an update";
  case 32:
    return "an unexpected reset";
  case 33:
    return "a fault";
  case 34:
    return "a timeout, such as the watchdog's";
  case 35:
    return "overheating";
  case 36:
    return "a loss of power";
  case 37:
    return "the power button";
  }
  return "no known cause";
}

const char *nameOfSource(uint8_t source) {
  switch (source) {
  case 1u << 1:
    return "hardware";
  case 1u << 2:
    return "firmware";
  case 1u << 3:
    return "software";
  case 1u << 4:
    return "a supervisor";
  }
  return "unknown";
}

void reportFirmwareReset(const boot::firmware::ResetReason &reset) {
  char vendor[2 * sizeof(reset.vendor) + 1] = {};
  for (size_t index = 0; index < reset.vendorSize; ++index) {
    snprintf(vendor + 2 * index, sizeof(vendor) - 2 * index, "%02x", reset.vendor[index]);
  }

  printf("Last reset: %s (firmware's reason %u, source %s%s%s).\n", nameOfReason(reset.reason),
         reset.reason, nameOfSource(reset.source), reset.vendorSize ? ", vendor data " : "",
         vendor);
}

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

void reportLastReset() {
  if (auto *acpi = fchAcpiMmio()) {
    reportFchReset(acpi + kFchPmOffset);
  }

  const auto &tables = boot::firmware::readTables();
  if (tables.hasResetReason) {
    reportFirmwareReset(tables.resetReason);
  }
}
} // namespace desktop::kernel::chipset
