#include <common/kprintf.h>
#include <machine/platform_init.h>
#include <mm/boot.h>
#include <mm/page_db.h>
#include <process/boot.h>
#include <stdint.h>

namespace desktop::kernel::arch::arm64 {

extern "C" uint64_t initial_stack[1024] __attribute__((aligned(16))) = {};

extern "C" void main(uint32_t dtb_ptr32) {
  mm::boot::pagingInit();
  machine::boot::platformInit();
  process::boot::processInit();

  uint64_t reg;
  asm volatile("mrs %0, ID_AA64MMFR0_EL1" : "=r"(reg));
  kprintf("ID_AA64MMFR0_EL1 0x%x", reg);
}

extern "C" void exc_handler(unsigned long type, unsigned long esr, unsigned long elr,
                            unsigned long spsr, unsigned long far) {
  switch (type) {
  case 0:
    puts("Synchronous");
    break;
  case 1:
    puts("IRQ");
    break;
  case 2:
    puts("FIQ");
    break;
  case 3:
    puts("SError");
    break;
  }
  // decode exception type (some, not all. See ARM DDI0487B_b chapter D10.2.28)
  switch (esr >> 26) {
  case 0b000000:
    puts("Unknown");
    break;
  case 0b000001:
    puts("Trapped WFI/WFE");
    break;
  case 0b001110:
    puts("Illegal execution");
    break;
  case 0b010101:
    puts("System call");
    break;
  case 0b100000:
    puts("Instruction abort, lower EL");
    break;
  case 0b100001:
    puts("Instruction abort, same EL");
    break;
  case 0b100010:
    puts("Instruction alignment fault");
    break;
  case 0b100100:
    puts("Data abort, lower EL");
    break;
  case 0b100101:
    puts("Data abort, same EL");
    break;
  case 0b100110:
    puts("Stack alignment fault");
    break;
  case 0b101100:
    puts("Floating point");
    break;
  default:
    puts("Unknown");
    break;
  }
  // decode data abort cause
  if (esr >> 26 == 0b100100 || esr >> 26 == 0b100101) {
    switch ((esr >> 2) & 0x3) {
    case 0:
      puts("Address size fault");
      break;
    case 1:
      puts("Translation fault");
      break;
    case 2:
      puts("Access flag fault");
      break;
    case 3:
      puts("Permission fault");
      break;
    }
    switch (esr & 0x3) {
    case 0:
      puts(" at level 0");
      break;
    case 1:
      puts(" at level 1");
      break;
    case 2:
      puts(" at level 2");
      break;
    case 3:
      puts(" at level 3");
      break;
    }
  }
  // no return from exception for now
  while (1)
    ;
}

} // namespace desktop::kernel::arch::arm64