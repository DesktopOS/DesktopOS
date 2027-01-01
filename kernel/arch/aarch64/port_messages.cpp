/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Message interrupts through a Mac's PCIe ports
 *   Desktop Kernel Core Component
 **********************************************************/
#include "message_lines.h"

#include <algorithm>
#include <arch/aic.h>
#include <arch/interrupt_controller.h>
#include <arch/interrupt_lines.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>

// A Mac's PCIe ports turn their devices' messages into interrupts themselves: each watches for
// writes to one address, before the IOMMU sees them, and raises the line of the AIC whose place in
// the host's range was written. The host's driver gives the ports the address
// (drivers/README.md#a-macs-pcie-host).
namespace desktop::kernel {
namespace {
MessageLines Lines;

bool allocate(uint32_t, unsigned &line) { return Lines.take(line); }
void release(uint32_t, unsigned line) { Lines.release(line); }

// There is no choosing the processor an AIC gives a line to.
bool target(uint32_t, unsigned line, uint64_t, uint64_t &address, uint32_t &data) {
  if (!Lines.taken(line)) {
    return false;
  }
  address = kPortMessageAddress;
  data = line - Lines.first();
  return true;
}

physaddr_t doorbell() { return kPortMessageAddress; }

constexpr MessageInterruptController Controller = {allocate, release, target, doorbell};
} // namespace

bool initializePortMessages(unsigned first, unsigned count) {
  if ((first < kSharedInterruptBase) || (first >= wiredInterruptLineCount()) || !count) {
    return false;
  }
  count = std::min(count, wiredInterruptLineCount() - first);
  Lines.reset(first, count);
  installMessageInterruptController(Controller);

  DbgPrintf("PCIe messages raising interrupts %u-%u", first, first + count - 1);
  return true;
}
} // namespace desktop::kernel
