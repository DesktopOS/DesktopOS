/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The chipset's watchdog timer
 *   Desktop Kernel Core Component
 **********************************************************/
#include "watchdog.h"

#include "chipset.h"

#include <algorithm>
#include <arch/port.h>
#include <cstdint>
#include <cstdio>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/power.h>
#include <kernel/spinlock.h>
#include <machine/firmware_tables.h>

// The PC's hardware watchdog: a counter in the chipset that resets the machine unless the kernel
// reloads it in time. Three kinds of chipset are known, each found by the PCI function that carries
// it, read through configuration mechanism one before user space starts: the TCO timer of Intel's
// ICH9, which is QEMU's q35, that of Intel's chipsets since Cannon Lake, which is the XPS 13's, and
// the watchdog of AMD's FCH since Zen, which is the EliteBook's. See kernel/watchdog.md.
//
// The kernel rather than a driver, since the watchdog stands for the kernel's own ability to keep
// going: the lockup watchdog thread pets it, and a driver process could carry on petting a machine
// whose kernel had stopped scheduling.
namespace desktop::kernel {
namespace {

using chipset::configRead;
using chipset::configWrite;

// ICH9's LPC bridge at 00:1f.0, and the registers its TCO timer needs. ABASE is the ACPI I/O block,
// the TCO registers are 0x60 into it, and RCBA is the chipset configuration window holding GCS,
// whose NO_REBOOT bit keeps a second timeout from resetting the machine.
constexpr unsigned kLpcDevice = 0x1f;
constexpr uint32_t kIch9Lpc = 0x29188086;
constexpr unsigned kLpcAbase = 0x40;
constexpr unsigned kLpcRcba = 0xf0;
constexpr uint16_t kTcoOffset = 0x60;

// Where firmware puts RCBA on every ICH machine. QEMU's firmware leaves it disabled, so it is
// enabled here, at the same address.
constexpr uint32_t kRcbaBase = 0xfed1c000;
constexpr uint32_t kRcbaEnable = 1;
constexpr uint32_t kGcsOffset = 0x3410;
constexpr uint32_t kGcsNoReboot = 1u << 5;

// The SMBus function of Intel's chipsets since Cannon Lake, 00:1f.4, which says where their TCO
// registers are, and the functions Linux's i2c-i801 lists as having the kind used here
// (FEATURE_TCO_CNL, version 6 of its iTCO_wdt). Earlier ones with the same registers in the same
// function keep NO_REBOOT where only a window firmware hides reaches it.
constexpr unsigned kPchDevice = 0x1f;
constexpr unsigned kPchSmbusFunction = 4;
constexpr unsigned kPchTcoBase = 0x50;
constexpr unsigned kPchTcoControl = 0x54;
constexpr uint32_t kPchTcoEnable = 1u << 8;
constexpr uint32_t kPchTcoAddress = 0xffe0;
constexpr uint32_t kIntelVendor = 0x8086;
constexpr uint16_t kPchSmbus[] = {
    0x9da3, 0xa323,                 // Cannon Lake
    0x18df, 0x1bc9,                 // Cedar Fork, Emmitsburg
    0x34a3, 0x38a3,                 // Ice Lake
    0x02a3, 0x06a3,                 // Comet Lake
    0x4b23, 0x4da3,                 // Elkhart Lake, Jasper Lake
    0xa0a3, 0x43a3,                 // Tiger Lake
    0x7aa3, 0x51a3, 0x54a3, 0x7a23, // Alder Lake, Raptor Lake
    0x7e22, 0xae22, 0x7f23, 0x7722, // Meteor Lake, Arrow Lake
    0xe322, 0xe422, 0x4d22,         // Panther Lake, Wildcat Lake
    0x6e23,                         // Nova Lake
};

// SMI_EN, in the ACPI I/O block that starts with PM1's registers, whose control register is 4 into
// it: whether the chipset raises system management interrupts at all, and for the TCO's events.
constexpr uint16_t kPm1ControlOffset = 0x04;
constexpr uint16_t kSmiEnableOffset = 0x30;
constexpr uint32_t kSmiGlobal = 1u << 0;
constexpr uint32_t kSmiTco = 1u << 13;

// TCO registers. The timer counts 0.6 s ticks; its first expiry only sets TIMEOUT, reloads and may
// raise a system management interrupt, and the second, with TIMEOUT still set, resets the machine.
constexpr uint16_t kTcoReload = 0x00;
constexpr uint16_t kTco1Status = 0x04;
constexpr uint16_t kTco2Status = 0x06;
constexpr uint16_t kTco1Control = 0x08;
constexpr uint16_t kTcoTimer = 0x12;
constexpr uint16_t kTcoTimeout = 1u << 3;
constexpr uint16_t kTcoSecondTimeout = 1u << 1;
constexpr uint16_t kTcoBootStatus = 1u << 2;
constexpr uint16_t kTcoHalt = 1u << 11;

// The control register's NMI_NOW, which writing back as it reads inverts, and since Cannon Lake
// NO_REBOOT.
constexpr uint16_t kTcoNmiNow = 1u << 8;
constexpr uint16_t kTcoNoReboot = 1u << 0;
constexpr uint64_t kTcoMinimumTicks = 4;
constexpr uint64_t kTcoMaximumTicks = 0x3ff;

// A TCO timer can take its settings and never count, as the XPS 13 DX13260's does, which leaves the
// machine with no watchdog. A pet this long after the last reload that finds the count still within
// a tick of where the reload put it has found it standing, and two such pets in a row stop it.
constexpr uint64_t kTcoStandingMicroseconds = 2'000'000;
constexpr unsigned kTcoStandingPets = 2;

// The FCH's timer, in its ACPI MMIO block (chipset::fchAcpiMmio). Linux's sp5100_tco is the
// reference for the sequence.
constexpr size_t kFchWatchdogOffset = 0xb00;

// The power management registers that decode and enable it: the timer's own MMIO window at
// 0xfeb00000, the ACPI MMIO block it is also reachable through, and its resolution and disable
// bits.
constexpr size_t kFchDecodeEnable = 0x00;
constexpr uint8_t kFchWatchdogDecode = 1u << 7;
constexpr size_t kFchDecodeEnable3 = 0x03;
constexpr uint8_t kFchSecondResolution = 0x03;
constexpr uint8_t kFchWatchdogDisable = 0x0c;
constexpr size_t kFchIsaControl = 0x04;
constexpr uint8_t kFchMmioEnable = 1u << 1;
constexpr physaddr_t kFchWatchdogWindow = 0xfeb00000;

// The timer: a control word and a count, in seconds at the resolution set above.
constexpr size_t kFchControl = 0;
constexpr size_t kFchCount = 1;
constexpr uint32_t kFchRunning = 1u << 0;
constexpr uint32_t kFchFired = 1u << 1;
constexpr uint32_t kFchPowerOff = 1u << 2;
constexpr uint32_t kFchDisabled = 1u << 3;
constexpr uint32_t kFchTrigger = 1u << 7;
constexpr uint64_t kFchMaximumCount = 0xffff;

enum class Chip { kNone, kIch9, kPch, kFch };

// Which chipset this is and the registers it needs mapped, found and mapped by the first start and
// kept, so starting again after a suspend only writes registers.
Chip Found = Chip::kNone;
bool Probed = false;
uint16_t TcoBase = 0;
volatile uint32_t *IchGcs = nullptr;

// Whether firmware takes the PCH timer's first expiry, as a system management interrupt. It may
// reset the machine then rather than leave it to the second.
bool FirmwareTakesExpiry = false;
volatile uint8_t *FchPm = nullptr;
volatile uint32_t *FchTimer = nullptr;

// What the timer is set to, and whether it is running. Under WatchdogLock, since petting, stopping
// and a suspend can come from different processors.
bool Armed = false;
unsigned Seconds = 0;

// When a TCO timer was last reloaded, and how many pets in a row have found it standing since.
uint64_t ReloadedAt = 0;
unsigned StandingPets = 0;
Spinlock WatchdogLock("watchdog", Irql::kHigh);

void *mapRegisters(physaddr_t address, size_t size) {
  return mapIoSpace(address, size, MemoryPermissions::kReadWrite, MemoryCache::kStrongUncacheable);
}

const char *nameOf(Chip chip) {
  switch (chip) {
  case Chip::kIch9:
    return "the ICH9 TCO timer";
  case Chip::kPch:
    return "the PCH TCO timer";
  case Chip::kFch:
    return "the FCH watchdog timer";
  case Chip::kNone:
    break;
  }
  return nullptr;
}

uint16_t tcoControl() {
  return static_cast<uint16_t>(readPort16(TcoBase + kTco1Control) & ~kTcoNmiNow);
}

// Finds the TCO timer of an Intel chipset since Cannon Lake, and says what state firmware left it
// in.
bool probePch() {
  auto id = configRead(kPchDevice, kPchSmbusFunction, 0);
  if (((id & 0xffff) != kIntelVendor) ||
      !std::ranges::contains(kPchSmbus, static_cast<uint16_t>(id >> 16)) ||
      !(configRead(kPchDevice, kPchSmbusFunction, kPchTcoControl) & kPchTcoEnable)) {
    return false;
  }

  TcoBase = static_cast<uint16_t>(configRead(kPchDevice, kPchSmbusFunction, kPchTcoBase) &
                                  kPchTcoAddress);
  if (!TcoBase) {
    return false;
  }

  // The interrupt is left as firmware has it, since it is also how firmware hears of other things
  // the TCO block watches, such as writes to its flash.
  uint32_t interrupts = 0;
  const auto &tables = boot::firmware::readTables();
  if (tables.hasSleepControl && ((tables.pm1aControlPort & 0x7f) == kPm1ControlOffset)) {
    interrupts = readPort32(
        static_cast<uint16_t>(tables.pm1aControlPort - kPm1ControlOffset + kSmiEnableOffset));
    FirmwareTakesExpiry = (interrupts & kSmiGlobal) && (interrupts & kSmiTco);
  }

  printf("Watchdog: %s is at port %#x (control %04x, status %04x %04x, SMI enable %08x).\n",
         nameOf(Chip::kPch), TcoBase, readPort16(TcoBase + kTco1Control),
         readPort16(TcoBase + kTco1Status), readPort16(TcoBase + kTco2Status), interrupts);
  return true;
}

// Finds the chipset and maps what its timer needs. Allocates, so it runs at passive level, before
// the lock.
void probe() {
  if (configRead(kLpcDevice, 0, 0) == kIch9Lpc) {
    TcoBase = static_cast<uint16_t>((configRead(kLpcDevice, 0, kLpcAbase) & 0xff80) + kTcoOffset);
    auto page = kRcbaBase + (kGcsOffset & ~uint32_t{kPageSize - 1});
    IchGcs = static_cast<volatile uint32_t *>(mapRegisters(page, kPageSize)) +
             (kGcsOffset % kPageSize) / sizeof(uint32_t);
    Found = Chip::kIch9;
    return;
  }

  if (probePch()) {
    Found = Chip::kPch;
    return;
  }

  if (auto *acpi = chipset::fchAcpiMmio()) {
    FchPm = acpi + chipset::kFchPmOffset;

    // The timer is reachable in the ACPI MMIO block when that is decoded, which firmware usually
    // leaves on; otherwise through its own window, which decoding the timer turns on.
    if (FchPm[kFchIsaControl] & kFchMmioEnable) {
      FchTimer = reinterpret_cast<volatile uint32_t *>(acpi + kFchWatchdogOffset);
    } else {
      FchPm[kFchDecodeEnable] = static_cast<uint8_t>(FchPm[kFchDecodeEnable] | kFchWatchdogDecode);
      FchTimer = static_cast<volatile uint32_t *>(mapRegisters(kFchWatchdogWindow, kPageSize));
    }
    Found = Chip::kFch;
  }
}

// Stops the timer and clears what its last expiries left, saying in `fired` whether it reset the
// machine.
void haltTco(bool &fired) {
  writePort16(TcoBase + kTco1Control, tcoControl() | kTcoHalt);

  fired = readPort16(TcoBase + kTco2Status) & kTcoSecondTimeout;
  writePort16(TcoBase + kTco1Status, kTcoTimeout);
  writePort16(TcoBase + kTco2Status, kTcoSecondTimeout | kTcoBootStatus);
}

// Starts the timer, with each of its two expiries `ticks` of 0.6 s.
void runTco(uint64_t ticks) {
  ticks = std::clamp<uint64_t>(ticks, kTcoMinimumTicks, kTcoMaximumTicks);
  writePort16(TcoBase + kTcoTimer, static_cast<uint16_t>(ticks));
  writePort16(TcoBase + kTcoReload, 1);
  writePort16(TcoBase + kTco1Control, static_cast<uint16_t>(tcoControl() & ~kTcoHalt));
  ReloadedAt = getMonotonicTicks();
  StandingPets = 0;
}

// Reloads the timer, first counting whether it has stood still since the last reload.
void petTco() {
  auto now = getMonotonicTicks();
  auto count = readPort16(TcoBase + kTcoReload) & kTcoMaximumTicks;
  auto ticks = readPort16(TcoBase + kTcoTimer) & kTcoMaximumTicks;
  if ((now - ReloadedAt >= kTcoStandingMicroseconds) && (count + 1 >= ticks)) {
    ++StandingPets;
  } else {
    StandingPets = 0;
  }

  writePort16(TcoBase + kTco1Status, kTcoTimeout);
  writePort16(TcoBase + kTcoReload, 1);
  ReloadedAt = now;
}

// Two expiries make a reset, so each is half the time.
constexpr uint64_t halfTicks(unsigned seconds) { return (uint64_t{seconds} * 10 + 11) / 12; }
constexpr uint64_t wholeTicks(unsigned seconds) { return (uint64_t{seconds} * 10 + 5) / 6; }

// RCBA moves only if the firmware left it off, which is QEMU's, and then to where it is on every
// other ICH machine, which is where probe mapped GCS.
bool startIch9(unsigned seconds, bool &fired) {
  haltTco(fired);

  auto rcba = configRead(kLpcDevice, 0, kLpcRcba);
  if (!(rcba & kRcbaEnable)) {
    configWrite(kLpcDevice, 0, kLpcRcba, kRcbaBase | kRcbaEnable);
  } else if ((rcba & ~uint32_t{0x3fff}) != kRcbaBase) {
    return false;
  }
  *IchGcs = *IchGcs & ~kGcsNoReboot;

  runTco(halfTicks(seconds));
  return true;
}

// False if NO_REBOOT will not clear, as a strap or firmware can have it.
//
// Where firmware takes the first expiry it may reset the machine at that one, so that is the whole
// time away: at half of it, the reset could come before the lockup watchdog finds what is stuck.
// A firmware that leaves the first alone then resets the machine at twice the time.
bool startPch(unsigned seconds, bool &fired) {
  haltTco(fired);

  auto wanted = static_cast<uint16_t>(tcoControl() & ~kTcoNoReboot);
  writePort16(TcoBase + kTco1Control, wanted);
  if (tcoControl() != wanted) {
    return false;
  }

  runTco(FirmwareTakesExpiry ? wholeTicks(seconds) : halfTicks(seconds));
  return true;
}

// Sets the timer to count seconds and to reset rather than power off, and starts it. False if the
// firmware disabled it, which the kernel cannot undo.
bool startFch(unsigned seconds, bool &fired) {
  FchPm[kFchDecodeEnable3] = static_cast<uint8_t>(
      (FchPm[kFchDecodeEnable3] & ~kFchWatchdogDisable) | kFchSecondResolution);

  auto control = FchTimer[kFchControl];
  if (control & kFchDisabled) {
    return false;
  }

  // The fired bit clears when written back, after the count is set and before the timer runs.
  fired = control & kFchFired;
  control &= ~(kFchPowerOff | kFchRunning);
  FchTimer[kFchControl] = control & ~kFchFired;
  FchTimer[kFchCount] = static_cast<uint32_t>(std::min<uint64_t>(seconds, kFchMaximumCount));
  FchTimer[kFchControl] = control | kFchRunning;
  FchTimer[kFchControl] = FchTimer[kFchControl] | kFchTrigger;
  return true;
}

void pet() {
  switch (Found) {
  case Chip::kIch9:
  case Chip::kPch:
    petTco();
    break;
  case Chip::kFch:
    FchTimer[kFchControl] = FchTimer[kFchControl] | kFchTrigger;
    break;
  case Chip::kNone:
    break;
  }
}

void stop() {
  switch (Found) {
  case Chip::kIch9:
  case Chip::kPch:
    writePort16(TcoBase + kTco1Control, tcoControl() | kTcoHalt);
    break;
  case Chip::kFch:
    FchTimer[kFchControl] = FchTimer[kFchControl] & ~(kFchRunning | kFchFired);
    break;
  case Chip::kNone:
    break;
  }
}

bool start(unsigned seconds, bool &fired) {
  switch (Found) {
  case Chip::kIch9:
    return startIch9(seconds, fired);
  case Chip::kPch:
    return startPch(seconds, fired);
  case Chip::kFch:
    return startFch(seconds, fired);
  case Chip::kNone:
    break;
  }
  return false;
}
} // namespace

const char *machineWatchdogStart(unsigned seconds, bool &fired) {
  if (!Probed) {
    Probed = true;
    probe();
  }

  auto previous = WatchdogLock.acquire();
  fired = false;
  Seconds = seconds;
  Armed = start(seconds, fired);
  auto armed = Armed;
  WatchdogLock.release(previous);

  if (!armed) {
    if (Found != Chip::kNone) {
      printf("Watchdog: firmware keeps %s from restarting the machine.\n", nameOf(Found));
    }
    return nullptr;
  }
  if ((Found == Chip::kPch) && FirmwareTakesExpiry) {
    printf("Watchdog: firmware takes the timer's first expiry, and if it does nothing then, the "
           "restart comes after twice the time.\n");
  }
  return nameOf(Found);
}

void machineWatchdogPet() {
  auto previous = WatchdogLock.acquire();
  auto standing = false;
  if (Armed) {
    pet();
    if (StandingPets >= kTcoStandingPets) {
      stop();
      Armed = false;
      standing = true;
    }
  }
  WatchdogLock.release(previous);

  if (standing) {
    printf("Watchdog: %s does not count, so if the machine hangs it stays hung.\n", nameOf(Found));
  }
}

void machineWatchdogStop() {
  auto previous = WatchdogLock.acquire();
  if (Armed) {
    stop();
    Armed = false;
  }
  WatchdogLock.release(previous);
}

bool suspendWatchdog() {
  auto previous = WatchdogLock.acquire();
  auto armed = Armed;
  if (armed) {
    stop();
    Armed = false;
  }
  WatchdogLock.release(previous);
  return armed;
}

void resumeWatchdog(bool armed) {
  if (!armed) {
    return;
  }

  // Sleeping may have reset the chipset, so it is set up again from the start.
  auto previous = WatchdogLock.acquire();
  bool fired = false;
  Armed = start(Seconds, fired);
  auto started = Armed;
  WatchdogLock.release(previous);

  if (!started) {
    printf("Watchdog: %s did not start again after the sleep.\n", nameOf(Found));
  }
}
} // namespace desktop::kernel
