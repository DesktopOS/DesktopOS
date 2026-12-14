/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Stopping and suspending the PC, and naming its processors
 *   Desktop Kernel Core Component
 **********************************************************/
#include "watchdog.h"

#include <arch/boot.h>
#include <arch/port.h>
#include <cstdint>
#include <kernel/idle.h>
#include <kernel/kernel.h>
#include <kernel/power.h>
#include <kernel/processor.h>
#include <machine/firmware_tables.h>

namespace desktop::kernel {
namespace {
// The chipset's reset control register. Bit 1 requests the reset and bit 2 selects hard over soft;
// firmware writes both together.
constexpr uint16_t kResetControlPort = 0xcf9;
constexpr uint8_t kHardReset = 0x06;

// The keyboard controller's command port and the command that pulses the processor's reset line.
// Older than the register above, and works on machines that ignore it.
constexpr uint16_t kControllerCommandPort = 0x64;
constexpr uint8_t kPulseReset = 0xfe;

// Loaded last: an empty IDT. The next fault has no handler, nor does the double fault, and the
// triple fault resets the machine.
struct [[gnu::packed]] DescriptorTableRegister {
  uint16_t limit;
  uint64_t base;
};

// The FACS fields a suspend writes: the 32-bit real-mode waking vector, and ACPI 2.0's 64-bit one,
// which firmware uses in preference when nonzero and which this kernel leaves zero. Version 1 and
// later have the second, in a table at least 32 bytes long.
struct [[gnu::packed]] Facs {
  char signature[4];
  uint32_t length;
  uint32_t hardwareSignature;
  uint32_t wakingVector;
  uint32_t globalLock;
  uint32_t flags;
  uint64_t extendedWakingVector;
  uint8_t version;
};

struct SleepRegisters {
  uint16_t pm1aPort;
  uint16_t pm1bPort;
  uint32_t pm1aControl;
  uint32_t pm1bControl;
  volatile Facs *facs;
};

// Mapped on the first suspend and kept, since mapping allocates and the write happens with every
// other processor stopped.
volatile Facs *MappedFacs;

// Called on the boot processor with every other processor stopped and interrupts off. The firmware
// resumes at the trampoline in real mode: CS:IP from the vector, so 0x8000 enters at offset zero
// of segment 0x800, which is where a SIPI with vector 8 enters too.
void enterSleep(void *context) {
  auto &registers = *static_cast<const SleepRegisters *>(context);

  registers.facs->wakingVector =
      static_cast<uint32_t>(reinterpret_cast<uintptr_t>(boot::StartApCode));
  if ((registers.facs->length >= 32) && (registers.facs->version >= 1)) {
    registers.facs->extendedWakingVector = 0;
  }
  asm volatile("wbinvd" ::: "memory");

  // The PM1 control registers are 16 bits wide, the width ACPICA writes them with.
  writePort16(registers.pm1aPort, static_cast<uint16_t>(registers.pm1aControl));
  if (registers.pm1bPort) {
    writePort16(registers.pm1bPort, static_cast<uint16_t>(registers.pm1bControl));
  }

  // The machine stops during the write. A machine still running a tenth of a second later did not
  // accept the sleep type.
  stall(100000);
}

void waitBriefly() {
  // Reading the controller's status port takes about a microsecond and has no side effects, giving
  // the chipset time between reset attempts.
  for (unsigned i = 0; i < 1000; ++i) {
    (void)readPort8(kControllerCommandPort);
  }
}
} // namespace

SystemCallError machineProcessorNumber(uint32_t firmwareId, unsigned &number) {
  uint64_t apicId = 0;
  auto found = false;
  for (const auto &entry : boot::firmware::madtEntries()) {
    if ((entry.kind == boot::firmware::MadtEntry::Kind::kProcessor) &&
        (entry.processor.processorId == firmwareId) && entry.processor.enabled) {
      apicId = entry.processor.apicId;
      found = true;
      break;
    }
  }
  if (!found) {
    return SystemCallError::kNotFound;
  }

  for (unsigned index = 0; index < NumProcessors; ++index) {
    if (pcb(static_cast<int>(index))->apicId == apicId) {
      number = index;
      return SystemCallError::kSuccess;
    }
  }

  // Described by the firmware but not started, as with smp=.
  return SystemCallError::kNotFound;
}

void machinePowerOff() {
  // Nothing else to do here: powering off a PC evaluates \_S5_ from the DSDT, which needs the AML
  // interpreter in the Acpi service. Returning reports that. See services/acpi/acpi.md.
  machineWatchdogStop();
}

SystemCallError machineSuspend(uint32_t pm1aControl, uint32_t pm1bControl) {
  const auto &tables = boot::firmware::readTables();
  if (!tables.hasSleepControl) {
    return SystemCallError::kNoCall;
  }

  if (!MappedFacs) {
    MappedFacs = static_cast<volatile Facs *>(
        mapIoSpace(tables.facs, sizeof(Facs), MemoryPermissions::kReadWrite));
  }

  SleepRegisters registers = {.pm1aPort = tables.pm1aControlPort,
                              .pm1bPort = tables.pm1bControlPort,
                              .pm1aControl = pm1aControl,
                              .pm1bControl = pm1bControl,
                              .facs = MappedFacs};

  // The watchdog could reset a sleeping machine, and waking resets the chipset it was set up in.
  auto watching = suspendWatchdog();
  auto result = suspendProcessors(enterSleep, &registers);
  resumeWatchdog(watching);
  return result;
}

SystemCallError machineSuspendToIdle(const uint32_t *wakeLines, size_t count,
                                     SystemIdleWake &wake) {
  // The chipset keeps power, so the watchdog would go on counting while nothing pets it.
  auto watching = suspendWatchdog();
  auto result = freezeProcessors(wakeLines, count, wake);
  resumeWatchdog(watching);
  return result;
}

void machineReset() {
  machineWatchdogStop();
  machinePanicReset();

  // Nothing here can restart this machine.
  haltForever();
}

void machinePanicReset() {
  // Three methods, weakest first, each falling through if the machine ignored it. A successful
  // reset never returns, and the last leaves the processor shut down if it does not reset.
  writePort8(kResetControlPort, kHardReset);
  waitBriefly();

  writePort8(kControllerCommandPort, kPulseReset);
  waitBriefly();

  static constexpr DescriptorTableRegister kEmptyTable = {0, 0};
  asm volatile("lidt %0" ::"m"(kEmptyTable));
  asm volatile("int3");
}
} // namespace desktop::kernel
