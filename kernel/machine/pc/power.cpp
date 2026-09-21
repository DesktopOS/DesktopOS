/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Stopping the PC
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/port.h>
#include <cstdint>
#include <kernel/power.h>
#include <kernel/processor.h>

namespace desktop::kernel {
namespace {
// The chipset's reset control register. Bit 1 asks for the reset and bit 2 chooses a hard one over
// a soft one; writing both together is what every firmware does.
constexpr uint16_t kResetControlPort = 0xcf9;
constexpr uint8_t kHardReset = 0x06;

// The keyboard controller's command port, and the command that pulses the processor's reset line.
// Older than the register above and present on machines that ignore it.
constexpr uint16_t kControllerCommandPort = 0x64;
constexpr uint8_t kPulseReset = 0xfe;

// What the processor is pointed at last: an interrupt descriptor table with no entries. The fault
// that follows finds nothing to dispatch to, the double fault finds nothing either, and the third
// is what the machine answers with a reset.
struct [[gnu::packed]] DescriptorTableRegister {
  uint16_t limit;
  uint64_t base;
};

void waitBriefly() {
  // Reading the controller's status port takes about a microsecond and changes nothing, which is
  // the delay a chipset needs between being asked to reset and being asked again another way.
  for (unsigned i = 0; i < 1000; ++i) {
    (void)readPort8(kControllerCommandPort);
  }
}
} // namespace

void machinePowerOff() {
  // Nothing to do here. Turning a PC off is \_S5_ out of the DSDT, which needs the AML interpreter
  // and so belongs to the Acpi service; returning is how this says so. See services/acpi/acpi.md.
}

void machineReset() {
  // Three ways, weakest first, each falling through to the next when the machine ignored it. A
  // reset that worked never comes back, so reaching the line after one means it did not.
  writePort8(kResetControlPort, kHardReset);
  waitBriefly();

  writePort8(kControllerCommandPort, kPulseReset);
  waitBriefly();

  static constexpr DescriptorTableRegister kEmptyTable = {0, 0};
  asm volatile("lidt %0" ::"m"(kEmptyTable));
  asm volatile("int3");

  // A machine that survived all three is one nothing here can restart.
  haltForever();
}
} // namespace desktop::kernel
