#include "gpio.h"

#include <utility>

#include "mmio.h"

namespace desktop::kernel::machine::raspi4b {

namespace {

enum GpioRegs {
  kGpioBase = 0x200000,
  kGpfsel0 = kGpioBase + 0,                // GPIO function select 0
  kGpfsel1 = kGpioBase + 0x4,              // GPIO function select 1
  kGpfsel2 = kGpioBase + 0x8,              // GPIO function select 2
  kGpfsel3 = kGpioBase + 0xc,              // GPIO function select 3
  kGpfsel4 = kGpioBase + 0x10,             // GPIO function select 4
  kGpfsel5 = kGpioBase + 0x14,             // GPIO function select 5
  kGpioPupPdnCntrlReg0 = kGpioBase + 0xe4, // GPIO pull-up/pull-down 0
  kGpioPupPdnCntrlReg1 = kGpioBase + 0xe8, // GPIO pull-up/pull-down 1
  kGpioPupPdnCntrlReg2 = kGpioBase + 0xec, // GPIO pull-up/pull-down 2
  kGpioPupPdnCntrlReg3 = kGpioBase + 0xf0, // GPIO pull-up/pull-down 3
};

} // namespace

void Gpio::selectFunction(uint32_t pin, Mode mode) {
  // Determine function select register.
  const auto reg = kGpfsel0 + (pin / 10) * 4;
  const auto shift = (pin % 10) * 3;

  // Read old value and clear config for selected pin.
  auto val = Mmio::read(reg);
  const uint32_t mask = ~(0x7 << shift);
  val &= mask;

  // Set config for selected pin.
  val |= std::to_underlying(mode) << shift;
  Mmio::write(reg, val);
}

void Gpio::setPullUpPullDown(uint32_t pin, PuPd mode) {
  // Determine pull-up/pull-down register.
  const auto reg = kGpioPupPdnCntrlReg0 + (pin / 16) * 4;
  const auto shift = (pin % 16) * 2;

  // Read old value and clear config for selected pin.
  auto val = Mmio::read(reg);
  const uint32_t mask = ~(0x3 << shift);
  val &= mask;

  // Set config for selected pin.
  val |= std::to_underlying(mode) << shift;
  Mmio::write(reg, val);
}

} // namespace desktop::kernel::machine::raspi4b