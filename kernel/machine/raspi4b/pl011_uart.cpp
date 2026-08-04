#include "pl011_uart.h"

#include "gpio.h"
#include "mbox.h"
#include "mmio.h"

namespace desktop::kernel::machine::raspi4b {

namespace {

enum UartRegs {
  kUart0Base = 0x201000,
  kUartDr = kUart0Base + 0,      // Data
  kUartFr = kUart0Base + 0x18,   // Flag
  kUartIbrd = kUart0Base + 0x24, // Integer baud rate divisor
  kUartFbrd = kUart0Base + 0x28, // Fractional baud rate divisor
  kUartLcrh = kUart0Base + 0x2c, // Line control
  kUartCr = kUart0Base + 0x30,   // Control
  kUartImsc = kUart0Base + 0x38, // Interrupt mask set clear
};

enum FrBits {
  kFrBusy = 1 << 3,
  kFrTxFF = 1 << 5,
};

enum LcrhBits {
  kLcrhEnable = 1 << 4,
  kLcrhData8bits = 0x60,
};

enum CrBits {
  kCrUartEn = 1 << 0, // UART enable
  kCrTxE = 1 << 8,    // Transmit enable
};

enum ImscBits {
  kCtsmim = 1 << 1,
  kRxim = 1 << 4,
  kTxim = 1 << 5,
  kRtim = 1 << 6,
  kFeim = 1 << 7,
  kPeim = 1 << 8,
  kBeim = 1 << 9,
  kOeim = 1 << 10,
};

void waitTxFifo() {
  while ((Mmio::read(kUartFr) & kFrTxFF) != 0)
    ;
}
void waitUartBusy() {
  while ((Mmio::read(kUartFr) & kFrBusy) != 0)
    ;
}

} // namespace

void Pl011Uart::init() {
  // Disable UART0.
  Mmio::write(kUartCr, 0);
  waitUartBusy();

  // Flush FIFOs.
  Mmio::write(kUartLcrh, 0);

  // Set GPIO pins 14 and 15 to UART0 TX and RX.
  Gpio::selectFunction(14, Gpio::Mode::kAlt0);
  Gpio::selectFunction(15, Gpio::Mode::kAlt0);
  Gpio::setPullUpPullDown(14, Gpio::PuPd::kNone);
  Gpio::setPullUpPullDown(15, Gpio::PuPd::kNone);

  // Set UART clock to 48 MHz and set divisors to 115200 baud.
  Mbox::setClockRate(Mbox::Clock::kUart, 48000000, 0);
  Mmio::write(kUartIbrd, 0x1a); // 48MHz /(16 * 115200 baud)
  Mmio::write(kUartFbrd, 3);    // Fraction = 3/64

  // Configure data frame format and enable FIFO.
  Mmio::write(kUartLcrh, kLcrhEnable | kLcrhData8bits);

  // Mask all interrupts.
  Mmio::write(kUartImsc, kCtsmim | kRxim | kTxim | kRtim | kFeim | kPeim | kBeim | kOeim);

  // Enable transmission.
  Mmio::write(kUartCr, kCrTxE);

  // Enable UART.
  Mmio::write(kUartCr, kCrUartEn | kCrTxE);
}

void Pl011Uart::write(const char *data, size_t size) {
  for (size_t i = 0; i < size; ++i) {
    waitTxFifo();
    Mmio::write(kUartDr, *data);
    ++data;
  }
}

extern "C" {

struct __llvm_libc_stdio_cookie {
  bool padding;
};
struct __llvm_libc_stdio_cookie __llvm_libc_stdin_cookie;
struct __llvm_libc_stdio_cookie __llvm_libc_stdout_cookie;
struct __llvm_libc_stdio_cookie __llvm_libc_stderr_cookie;

size_t __llvm_libc_stdio_read(void *cookie, char *buf, size_t size) { return 0; }

size_t __llvm_libc_stdio_write(void *cookie, const char *buf, size_t size) {
  Pl011Uart::write(buf, size);
  return size;
}
}

} // namespace desktop::kernel::machine::raspi4b