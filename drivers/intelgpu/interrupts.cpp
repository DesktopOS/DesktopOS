/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GPU's interrupts
 *   Desktop Drivers
 **********************************************************/
#include "interrupts.h"

#include "gt_registers.h"

#include <base/log.h>
#include <chrono>
#include <exception>
#include <vector>

namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;

// How long gt_engine_identity waits for an identity to be valid.
constexpr auto kIdentityTimeout = 100us;
// How many invalid identities are logged.
constexpr unsigned kLoggedInvalid = 8;
} // namespace

bool Interrupts::start(base::DeviceRef access, volatile uint8_t *configuration) {
  // dg1_irq_reset: the master off, then gt_irq_reset's every GT source disabled and masked.
  mmio_.write(gt::kMasterTileInterrupt, 0);
  (void)mmio_.read(gt::kMasterTileInterrupt);
  mmio_.write(gt::kRenderCopyInterruptEnable, 0);
  mmio_.write(gt::kVcsVecsInterruptEnable, 0);
  mmio_.write(gt::kCcsInterruptEnable, 0);
  for (auto mask : {gt::kRcs0InterruptMask, gt::kBcsInterruptMask, gt::kBcs78InterruptMask,
                    gt::kVcs01InterruptMask, gt::kVcs23InterruptMask, gt::kVecs01InterruptMask,
                    gt::kCcs01InterruptMask, gt::kCcs23InterruptMask}) {
    mmio_.write(mask, ~0u);
  }
  mmio_.write(gt::kGscInterruptEnable, 0);
  mmio_.write(gt::kGscInterruptMask, ~0u);
  mmio_.write(gt::kHeci2InterruptMask, ~0u);
  mmio_.write(gt::kCryptoInterruptEnable, 0);
  mmio_.write(gt::kCryptoInterruptMask, ~0u);
  mmio_.write(gt::kGpmInterruptEnable, 0);
  mmio_.write(gt::kGpmInterruptMask, ~0u);
  mmio_.write(gt::kGucInterruptEnable, 0);
  mmio_.write(gt::kGucInterruptMask, ~0u);

  // mask_and_disable for the PCU's and GU_MISC's blocks, which nothing here takes.
  for (auto block : {gt::kPcuInterrupts, gt::kGuMiscInterrupts}) {
    mmio_.write(block + 4, ~0u);
    (void)mmio_.read(block + 4);
    mmio_.write(block + 0xc, 0);
    for (unsigned clear = 0; clear < 2; ++clear) {
      mmio_.write(block + 8, ~0u);
      (void)mmio_.read(block + 8);
    }
  }
  // The display's master off until the display enables it (Presenting::takeInterrupts).
  mmio_.write(reg::kDisplayInterruptControl, 0);
  // dg1_irq_reset_mstr: the graphics master's status last, so nothing below latches it again.
  mmio_.write(gt::kGraphicsMaster, ~0u);

  uint64_t address = 0;
  uint32_t data = 0;
  try {
    interrupt_ = base::InterruptRef::createMessage(access, address, data);
  } catch (const std::exception &thrown) {
    base::logError("GPU: no message interrupt for the GPU: %s.", thrown.what());
    return false;
  }
  pci_.probe(configuration);
  if (pci_.neededRegisters()) {
    base::logError("GPU: its MSI-X table is in a BAR the driver does not map.");
    return false;
  }
  volatile uint8_t *bars[6] = {};
  const char *reason = nullptr;
  if (!pci_.programOneVector(bars, address, data, reason)) {
    base::logError("GPU: its message interrupt could not be programmed: %s.", reason);
    return false;
  }
  executor_.spawn(pump());
  mmio_.write(gt::kMasterTileInterrupt, gt::kMasterTileEnable);
  (void)mmio_.read(gt::kMasterTileInterrupt);
  base::logInfo("GPU: interrupts by %s, address %llx data %x.", pci_.usesMsix() ? "MSI-X" : "MSI",
                static_cast<unsigned long long>(address), data);
  return true;
}

base::Task Interrupts::pump() {
  for (;;) {
    auto status = co_await base::Awaitable(executor_, interrupt_.handle());
    if (status != SystemCallError::kSuccess) {
      base::logWarning("GPU: waiting for its interrupt failed with %ld.",
                       static_cast<long>(status));
      co_return;
    }
    ++interrupts_;
    handle();
  }
}

// dg1_irq_handler, gt_irq_handler and, through onDisplay, xe_display_irq_handler for the one tile:
// the master off while the sources are read and acknowledged, then the kernel's object, then the
// master on again, which sends another message at once if anything arrived meanwhile.
void Interrupts::handle() {
  mmio_.write(gt::kMasterTileInterrupt, 0);
  auto tile = mmio_.read(gt::kMasterTileInterrupt);
  std::vector<Source> sources;
  if (tile) {
    mmio_.write(gt::kMasterTileInterrupt, tile);
  }
  if (tile & 1) {
    auto master = mmio_.read(gt::kGraphicsMaster);
    if (master == ~0u) {
      base::logError("GPU: its interrupt master reads all ones; the device is not answering.");
      interrupt_.acknowledge();
      return;
    }
    mmio_.write(gt::kGraphicsMaster, master);
    for (unsigned bank = 0; bank < 2; ++bank) {
      if (!(master & (1u << bank))) {
        continue;
      }
      auto dword = mmio_.read(gt::gtInterruptDword(bank));
      for (unsigned bit = 0; bit < 32; ++bit) {
        if (!(dword & (1u << bit))) {
          continue;
        }
        mmio_.write(gt::iirSelector(bank), 1u << bit);
        uint32_t identity = 0;
        if (!mmio_.spin(gt::interruptIdentity(bank), gt::kIdentityValid, gt::kIdentityValid,
                        kIdentityTimeout, &identity)) {
          if (invalid_++ < kLoggedInvalid) {
            base::logError("GPU: interrupt bank %u bit %u's identity %08x is not valid.", bank, bit,
                           identity);
          }
          continue;
        }
        mmio_.write(gt::interruptIdentity(bank), identity);
        sources.push_back({.engineClass = (identity >> 16) & 0x7,
                           .instance = (identity >> 20) & 0x3f,
                           .bits = static_cast<uint16_t>(identity)});
      }
      mmio_.write(gt::gtInterruptDword(bank), dword);
    }
    if ((master & gt::kDisplayInterrupt) && onDisplay) {
      onDisplay();
    }
  }
  interrupt_.acknowledge();
  mmio_.write(gt::kMasterTileInterrupt, gt::kMasterTileEnable);
  if (onSource) {
    for (const auto &source : sources) {
      onSource(source);
    }
  }
}
} // namespace desktop::intel_gpu
