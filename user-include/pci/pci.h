/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PCI function helpers
 *   Desktop PCI Library
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>

namespace desktop::pci {

// The common setup every bus-mastering PCI driver needs and is easy to get subtly wrong: enabling
// memory and DMA, discovering MSI-X/MSI, identifying any BAR containing an MSI-X table, and
// programming one vector. Firmware routes neither pins nor messages here; it only assigns the
// function's windows.
class Export Function {
public:
  void probe(volatile void *configuration);

  uint32_t neededRegisters() const { return needed_; }
  bool programOneVector(volatile uint8_t *const *bars, uint64_t address, uint32_t data,
                        const char *&reason);

  bool usesMsix() const { return selected_ == Selection::kMsix; }
  bool usesMsi() const { return selected_ == Selection::kMsi; }

private:
  enum class Selection { kNone, kMsix, kMsi };

  volatile uint8_t *configuration_ = nullptr;
  uint16_t msixCapability_ = 0;
  uint16_t msiCapability_ = 0;
  uint8_t msixBar_ = 0;
  uint32_t msixOffset_ = 0;
  uint32_t needed_ = 0;
  Selection selected_ = Selection::kNone;
};
} // namespace desktop::pci
