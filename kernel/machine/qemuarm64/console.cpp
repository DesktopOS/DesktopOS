/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/boot.h>
#include <kernel/console.h>
#include <kernel/debug.h>

// The virt board has no display. QEMU gives it a virtio-gpu only if one is asked for, and nothing
// asks, so the console and the debug port are the same PL011 -- which is why this file is so much
// shorter than the PC's, where console.cpp drives VGA text mode and mirrors into serial.cpp.
//
// The colour and cursor calls are accepted and dropped rather than refused: they are how a caller
// says what it means, not a demand that the hardware be able to do it, and
// kernel/syscall/console.cpp offers them to user mode whatever the machine underneath is.

namespace desktop::kernel::boot {
// Nothing to map. The only device this machine has a driver for is the PL011, and the Device block
// descriptor that kernel/arch/aarch64 installs over the gigabyte below kernel_mapping_addr already
// reaches it -- which is the whole reason that block exists.
void machineMapEarlyDevices() {}
} // namespace desktop::kernel::boot

namespace desktop::kernel::console {

void clearScreen() {
  // The ANSI erase-display and cursor-home sequence, which is what a terminal on the other end of
  // the port understands. Harmless if there is a log file there instead.
  debugWrite("\033[2J\033[H", 7);
}

void initialize() {}

// The port is usable from the first instruction after the MMU comes on -- the device gigabyte that
// start.S maps is what makes that true -- so unlike the PC there is no window during which console
// output has nowhere to go.
bool isInitialized() { return true; }

void setBackgroundColor(Color color) {}

void setCursorPosition(unsigned x, unsigned y) {}

void setForegroundColor(Color color) {}

void write(const char *buffer, size_t length) { debugWrite(buffer, length); }

// No locks and no state, for the reason <kernel/console.h> gives: a panic can arrive with any of
// the machine's state half written, including this port's.
void panicWrite(const char *message) {
  debugWrite("\n", 1);
  while (*message) {
    debugWrite(message, 1);
    ++message;
  }
}
} // namespace desktop::kernel::console
