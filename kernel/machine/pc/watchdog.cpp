/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The chipset's watchdog timer
 *   Desktop Kernel Core Component
 **********************************************************/
#include "watchdog.h"

#include <algorithm>
#include <arch/port.h>
#include <cstdint>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/power.h>
#include <kernel/spinlock.h>

// The PC's hardware watchdog: a counter in the chipset that resets the machine unless the kernel
// reloads it in time. Two chipsets are known, each found by the PCI function that carries it, read
// through configuration mechanism one before user space starts: the TCO timer of Intel's ICH9,
// which is QEMU's q35, and the watchdog of AMD's FCH since Zen, which is the laptop's. See
// kernel/watchdog.md.
//
// The kernel rather than a driver, since the watchdog stands for the kernel's own ability to keep
// going: the lockup watchdog thread pets it, and a driver process could carry on petting a machine
// whose kernel had stopped scheduling.
namespace desktop::kernel {
namespace {

// Configuration mechanism one: an address written to one port and a dword through the other. User
// space reaches configuration space through ECAM instead, so the two never interleave; this is used
// only before user space starts and while every other processor is stopped for a suspend.
constexpr uint16_t kConfigAddress = 0xcf8;
constexpr uint16_t kConfigData = 0xcfc;

uint32_t configRead(unsigned device, unsigned function, unsigned offset) {
  writePort32(kConfigAddress, 0x80000000u | (device << 11) | (function << 8) | (offset & 0xfc));
  return readPort32(kConfigData);
}

void configWrite(unsigned device, unsigned function, unsigned offset, uint32_t value) {
  writePort32(kConfigAddress, 0x80000000u | (device << 11) | (function << 8) | (offset & 0xfc));
  writePort32(kConfigData, value);
}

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

// TCO registers. The timer counts 0.6 s ticks; its first expiry only sets TIMEOUT and reloads, and
// the second, with TIMEOUT still set, resets the machine.
constexpr uint16_t kTcoReload = 0x00;
constexpr uint16_t kTco1Status = 0x04;
constexpr uint16_t kTco2Status = 0x06;
constexpr uint16_t kTco1Control = 0x08;
constexpr uint16_t kTcoTimer = 0x12;
constexpr uint16_t kTcoTimeout = 1u << 3;
constexpr uint16_t kTcoSecondTimeout = 1u << 1;
constexpr uint16_t kTcoBootStatus = 1u << 2;
constexpr uint16_t kTcoHalt = 1u << 11;
constexpr uint64_t kTcoMinimumTicks = 4;
constexpr uint64_t kTcoMaximumTicks = 0x3ff;

// The FCH's SMBus function at 00:14.0, which identifies it: revision 0x51 and later is Zen's, with
// its registers in the ACPI MMIO block. Linux's sp5100_tco is the reference for the sequence.
constexpr unsigned kSmbusDevice = 0x14;
constexpr uint32_t kFchSmbus = 0x790b1022;
constexpr uint32_t kFchMinimumRevision = 0x51;
constexpr physaddr_t kFchAcpiMmio = 0xfed80000;
constexpr size_t kFchPmOffset = 0x300;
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

enum class Chip { kNone, kIch9, kFch };

// Which chipset this is and the registers it needs mapped, found and mapped by the first start and
// kept, so starting again after a suspend only writes registers.
Chip Found = Chip::kNone;
bool Probed = false;
uint16_t TcoBase = 0;
volatile uint32_t *IchGcs = nullptr;
volatile uint8_t *FchPm = nullptr;
volatile uint32_t *FchTimer = nullptr;

// What the timer is set to, and whether it is running. Under WatchdogLock, since petting, stopping
// and a suspend can come from different processors.
bool Armed = false;
unsigned Seconds = 0;
Spinlock WatchdogLock(Irql::kHigh);

void *mapRegisters(physaddr_t address, size_t size) {
  return mapIoSpace(address, size, MemoryPermissions::kReadWrite, MemoryCache::kStrongUncacheable);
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

  if ((configRead(kSmbusDevice, 0, 0) == kFchSmbus) &&
      ((configRead(kSmbusDevice, 0, 8) & 0xff) >= kFchMinimumRevision)) {
    auto *acpi = static_cast<volatile uint8_t *>(mapRegisters(kFchAcpiMmio, kPageSize));
    FchPm = acpi + kFchPmOffset;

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

// RCBA moves only if the firmware left it off, which is QEMU's, and then to where it is on every
// other ICH machine, which is where probe mapped GCS.
bool startIch9(unsigned seconds, bool &fired) {
  writePort16(TcoBase + kTco1Control, readPort16(TcoBase + kTco1Control) | kTcoHalt);

  fired = readPort16(TcoBase + kTco2Status) & kTcoSecondTimeout;
  writePort16(TcoBase + kTco1Status, kTcoTimeout);
  writePort16(TcoBase + kTco2Status, kTcoSecondTimeout | kTcoBootStatus);

  auto rcba = configRead(kLpcDevice, 0, kLpcRcba);
  if (!(rcba & kRcbaEnable)) {
    configWrite(kLpcDevice, 0, kLpcRcba, kRcbaBase | kRcbaEnable);
  } else if ((rcba & ~uint32_t{0x3fff}) != kRcbaBase) {
    return false;
  }
  *IchGcs = *IchGcs & ~kGcsNoReboot;

  // Two expiries make a reset, so each is half the time, in 0.6 s ticks.
  auto ticks =
      std::clamp<uint64_t>((uint64_t{seconds} * 10 + 11) / 12, kTcoMinimumTicks, kTcoMaximumTicks);
  writePort16(TcoBase + kTcoTimer, static_cast<uint16_t>(ticks));
  writePort16(TcoBase + kTcoReload, 1);
  writePort16(TcoBase + kTco1Control, readPort16(TcoBase + kTco1Control) & ~kTcoHalt);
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
    writePort16(TcoBase + kTco1Status, kTcoTimeout);
    writePort16(TcoBase + kTcoReload, 1);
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
    writePort16(TcoBase + kTco1Control, readPort16(TcoBase + kTco1Control) | kTcoHalt);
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
    return nullptr;
  }
  return (Found == Chip::kIch9) ? "the ICH9 TCO timer" : "the FCH watchdog timer";
}

void machineWatchdogPet() {
  auto previous = WatchdogLock.acquire();
  if (Armed) {
    pet();
  }
  WatchdogLock.release(previous);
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

  // Sleeping reset the chipset, so it is set up again from the start.
  auto previous = WatchdogLock.acquire();
  bool fired = false;
  Armed = start(Seconds, fired);
  WatchdogLock.release(previous);
}
} // namespace desktop::kernel
