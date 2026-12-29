/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel serial debug support
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
#include "debug_int.h"
#include <arch/pte.h>

// The serial port the devicetree's stdout-path names, reached through the early devices gigabyte
// (earlyDeviceAddress). placeKernel maps that and calls selectConsole before the kernel is where it
// will run, so this works long before the memory manager exists, which is when a new port most
// needs to report problems.

namespace desktop {
namespace {
using kernel::boot::ConsoleKind;

kernel::boot::ConsoleDescription Console;

// Arm's PL011, the virt board's.
namespace pl011 {
constexpr size_t kData = 0x00;
constexpr size_t kFlags = 0x18;
constexpr size_t kControl = 0x30;
constexpr size_t kInterruptMask = 0x38;

constexpr uint32_t kFlagTransmitFull = 1 << 5;

constexpr uint32_t kControlUartEnable = 1 << 0;
constexpr uint32_t kControlTransmitEnable = 1 << 8;
constexpr uint32_t kControlReceiveEnable = 1 << 9;
} // namespace pl011

// A Mac's, which descends from Samsung's. OpenBSD's exuart.c is the reference.
namespace s5l {
constexpr size_t kControl = 0x04;
constexpr size_t kFifoStatus = 0x18;
constexpr size_t kTransmit = 0x20;

constexpr uint32_t kFifoTransmitFull = 1 << 9;

// The control register's enables for the interrupts of a receive timeout, the receive FIFO and the
// transmit FIFO.
constexpr uint32_t kControlInterrupts = (1 << 9) | (1 << 12) | (1 << 13);
} // namespace s5l

volatile uint32_t &consoleRegister(size_t offset) {
  return *static_cast<volatile uint32_t *>(kernel::earlyDeviceAddress(Console.registers + offset));
}
} // namespace

namespace kernel {

// Writes one character, once the transmit FIFO has room. Everything else is in
// kernel/kernel/debug.cpp.
void machineDebugPut(char c) {
  switch (Console.kind) {
  case ConsoleKind::kNone:
    break;
  case ConsoleKind::kPl011:
    while (consoleRegister(pl011::kFlags) & pl011::kFlagTransmitFull) {
      ;
    }
    consoleRegister(pl011::kData) = static_cast<uint8_t>(c);
    break;
  case ConsoleKind::kS5l:
    while (consoleRegister(s5l::kFifoStatus) & s5l::kFifoTransmitFull) {
      ;
    }
    consoleRegister(s5l::kTransmit) = static_cast<uint8_t>(c);
    break;
  }
}
} // namespace kernel

namespace kernel::boot {
void selectConsole(const ConsoleDescription &console) { Console = console; }

// The firmware has already configured the port, its rate included. This makes sure it can transmit
// and masks its interrupts, so the kernel starts from a known state.
void initializeDebugging() {
  switch (Console.kind) {
  case ConsoleKind::kNone:
    break;
  case ConsoleKind::kPl011:
    consoleRegister(pl011::kControl) = 0;
    consoleRegister(pl011::kInterruptMask) = 0;
    consoleRegister(pl011::kControl) =
        pl011::kControlUartEnable | pl011::kControlTransmitEnable | pl011::kControlReceiveEnable;
    break;
  case ConsoleKind::kS5l:
    consoleRegister(s5l::kControl) = consoleRegister(s5l::kControl) & ~s5l::kControlInterrupts;
    break;
  }
}
} // namespace kernel::boot
} // namespace desktop
