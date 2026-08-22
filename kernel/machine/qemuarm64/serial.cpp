/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel serial debug support
 *   Desktop Kernel Core Component
 **********************************************************/
#include "debug_int.h"

namespace desktop {
namespace {
// UART0 on the virt board, reached through the Device gigabyte that kernel/arch/aarch64's KernelL1
// maps at kernel_mapping_addr. That mapping is live from the instruction after the MMU comes on, so
// this is usable before the memory manager exists -- which is the point: the first thing a new port
// needs is a way to say what went wrong.
constexpr uintptr_t kUartBase = 0xffffffff80000000 + 0x09000000;

constexpr size_t kDataRegister = 0x00 / sizeof(uint32_t);
constexpr size_t kFlagRegister = 0x18 / sizeof(uint32_t);
constexpr size_t kInterruptMaskRegister = 0x38 / sizeof(uint32_t);
constexpr size_t kControlRegister = 0x30 / sizeof(uint32_t);

constexpr uint32_t kFlagTransmitFull = 1 << 5;

constexpr uint32_t kControlUartEnable = 1 << 0;
constexpr uint32_t kControlTransmitEnable = 1 << 8;
constexpr uint32_t kControlReceiveEnable = 1 << 9;

volatile uint32_t *const kUart = reinterpret_cast<volatile uint32_t *>(kUartBase);
} // namespace

namespace kernel {

// The one character the port takes. Everything above it lives in kernel/kernel/debug.cpp.
void machineDebugPut(char c) {
  // Wait for the transmit FIFO to have room.
  while (kUart[kFlagRegister] & kFlagTransmitFull) {
    ;
  }

  kUart[kDataRegister] = static_cast<uint8_t>(c);
}
} // namespace kernel

namespace kernel::boot {
// The virt board's firmware has already configured the port, and QEMU's model has no baud rate
// worth programming -- there is no divisor that changes anything. What this does is assert the
// three enables and mask every interrupt, so that the state the kernel finds is the state it
// arranged rather than whatever ran before it.
void initializeDebugging() {
  kUart[kControlRegister] = 0;
  kUart[kInterruptMaskRegister] = 0;
  kUart[kControlRegister] = kControlUartEnable | kControlTransmitEnable | kControlReceiveEnable;
}
} // namespace kernel::boot
} // namespace desktop
