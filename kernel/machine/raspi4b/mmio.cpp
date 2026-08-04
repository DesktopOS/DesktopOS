#include "mmio.h"

#include <common/kprintf.h>
#include <common/ptr.h>
#include <mm/pool.h>

namespace desktop::kernel::machine::raspi4b {
namespace {

// Use initial identity map before paging is enabled.
volatile uint32_t *kPeripheralBase = reinterpret_cast<volatile uint32_t *>(0xffff0000fe000000);
} // namespace

void Mmio::init() {
  kPeripheralBase = reinterpret_cast<volatile uint32_t *>(
      mm::mapIoSpace(0xfe000000, 0x2000000, mm::Permission::kReadWrite, mm::Cache::kDevice));
}

uint32_t Mmio::read(uint32_t reg) { return *addPtr(kPeripheralBase, reg); }

void Mmio::write(uint32_t reg, uint32_t val) { *addPtr(kPeripheralBase, reg) = val; }

} // namespace desktop::kernel::machine::raspi4b
