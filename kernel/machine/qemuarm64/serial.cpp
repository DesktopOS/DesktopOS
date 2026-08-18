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
constexpr uint32_t kFlagReceiveEmpty = 1 << 4;

constexpr uint32_t kControlUartEnable = 1 << 0;
constexpr uint32_t kControlTransmitEnable = 1 << 8;
constexpr uint32_t kControlReceiveEnable = 1 << 9;

volatile uint32_t *const kUart = reinterpret_cast<volatile uint32_t *>(kUartBase);
} // namespace

#ifdef DBG

static void serialWrite(char c) {
  // Wait for the transmit FIFO to have room.
  while (kUart[kFlagRegister] & kFlagTransmitFull)
    ;

  kUart[kDataRegister] = static_cast<uint8_t>(c);
}

// A bare newline goes out as a carriage return and a newline. The console treats the two
// characters separately, so callers that only ever send '\n' would otherwise reach a terminal on
// the other end of the port as a line feed with the column left where it was.
void debugWrite(const char *buffer, size_t length) {
  for (size_t i = 0; i < length; i++) {
    if ((buffer[i] == '\n') && (!i || (buffer[i - 1] != '\r'))) {
      serialWrite('\r');
    }

    serialWrite(buffer[i]);
  }
}

void debugPrintf(const char *filename, int line, const char *text, ...) {
  char message[256];
  snprintf(message, countof(message), "%s <%d>: ", filename, line);
  debugWrite(message, strlen(message));

  va_list args;
  va_start(args, text);
  vsprintf(message, text, args);
  va_end(args);

  debugWrite(message, strlen(message));
  debugWrite("\n", 1);
}

#else // DBG

// Both stay callable with DBG off: the console calls debugWrite unconditionally, and DbgPrintf
// compiles away at its call sites rather than here.
void debugWrite(const char *buffer, size_t length) {}

void debugPrintf(const char *filename, int line, const char *text, ...) {}

#endif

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
