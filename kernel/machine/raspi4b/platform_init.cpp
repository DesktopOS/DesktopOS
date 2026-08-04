#include <common/kprintf.h>
#include <machine/platform_init.h>
#include <mm/boot.h>
#include <stdint.h>

#include "mbox.h"
#include "mmio.h"
#include "pl011_uart.h"

namespace desktop::kernel::machine::boot {

void platformInit() {
  raspi4b::Pl011Uart::init();

  uint32_t base;
  uint32_t size;
  raspi4b::Mbox::getArmMemory(base, size);

  kprintf("RAM base: 0x%x, size 0x%x", base, size);
  const auto end = base + size;
  mm::boot::pageDbInit(end);
  mm::boot::markRangeFree(base, end);
  raspi4b::Mmio::init();
}

} // namespace desktop::kernel::machine::boot
