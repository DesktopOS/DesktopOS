/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel serial debug support
 *   Desktop Kernel Core Component
 **********************************************************/
#include "debug_int.h"
#include <arch/pte.h>

namespace desktop {
namespace {
// UART0 on the virt board, reached through the Device gigabyte (deviceAddress). That mapping is
// live from the instruction after the MMU is enabled, so this works before the memory manager
// exists, which is when a new port most needs to report problems.
constexpr kernel::physaddr_t kUartPhysical = 0x09000000;

constexpr size_t kDataRegister = 0x00 / sizeof(uint32_t);
constexpr size_t kFlagRegister = 0x18 / sizeof(uint32_t);
constexpr size_t kInterruptMaskRegister = 0x38 / sizeof(uint32_t);
constexpr size_t kControlRegister = 0x30 / sizeof(uint32_t);

constexpr uint32_t kFlagTransmitFull = 1 << 5;

constexpr uint32_t kControlUartEnable = 1 << 0;
constexpr uint32_t kControlTransmitEnable = 1 << 8;
constexpr uint32_t kControlReceiveEnable = 1 << 9;

volatile uint32_t *uart() {
  return static_cast<volatile uint32_t *>(kernel::deviceAddress(kUartPhysical));
}
} // namespace

namespace kernel {

// Writes one character. Everything else is in kernel/kernel/debug.cpp.
void machineDebugPut(char c) {
  // Wait for the transmit FIFO to have room.
  auto registers = uart();
  while (registers[kFlagRegister] & kFlagTransmitFull) {
    ;
  }

  registers[kDataRegister] = static_cast<uint8_t>(c);
}
} // namespace kernel

namespace kernel::boot {
// The firmware has already configured the port, and QEMU's model has no meaningful baud rate. This
// enables the UART, transmitter and receiver and masks every interrupt, so the kernel starts from a
// known state.
void initializeDebugging() {
  auto registers = uart();
  registers[kControlRegister] = 0;
  registers[kInterruptMaskRegister] = 0;
  registers[kControlRegister] = kControlUartEnable | kControlTransmitEnable | kControlReceiveEnable;
}
} // namespace kernel::boot
} // namespace desktop
