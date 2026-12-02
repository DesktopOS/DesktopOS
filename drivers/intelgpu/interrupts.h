/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GPU's interrupts
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <array>
#include <base/device.h>
#include <base/executor.h>
#include <base/interrupt.h>
#include <cstdint>
#include <functional>
#include <pci/pci.h>

namespace desktop::intel_gpu {

// The GPU's one message interrupt and the tree of registers behind it, walked as xe's
// dg1_irq_handler walks it for the one tile: the master tile register, the graphics master, and
// the GT's two banks of interrupt bits, each bit's source named by an identity register. The GT's
// engines and both GuCs report through it, and so does the display, whose own registers onDisplay
// reads.
class Interrupts {
public:
  // An interrupt's source, from its identity: an engine class and instance, and the bits that
  // source raised (its IIR). Class 4 is "other", whose instance 0 is the primary GT's GuC and 16
  // the media GT's.
  struct Source {
    unsigned engineClass;
    unsigned instance;
    uint16_t bits;
  };
  static constexpr unsigned kClassOther = 4;
  static constexpr unsigned kInstancePrimaryGuc = 0;
  static constexpr unsigned kInstanceMediaGuc = 16;

  Interrupts(base::Executor &executor, const Mmio &mmio) : executor_(executor), mmio_(mmio) {}

  // Resets the tree as xe_irq_reset does (every GT source disabled and masked, the PCU's and
  // GU_MISC's too, the display's master off), gives the function a message interrupt through
  // `configuration`, and enables the master. Sources are then enabled one by one. False after
  // logging.
  bool start(base::DeviceRef access, volatile uint8_t *configuration);

  // Called on the executor for each source an interrupt names, after it is acknowledged.
  std::function<void(const Source &)> onSource;
  // Called from the handler, with the master off, when the graphics master names the display: it
  // reads and acknowledges the display's own tree, which start left disabled
  // (GEN11_DISPLAY_INT_CTL), so it is called only once the display has enabled it.
  std::function<void()> onDisplay;

  uint64_t interrupts() const { return interrupts_; }

private:
  base::Task pump();
  void handle();

  base::Executor &executor_;
  const Mmio &mmio_;
  pci::Function pci_;
  base::Interrupt interrupt_;
  uint64_t interrupts_ = 0;
  unsigned invalid_ = 0;
};
} // namespace desktop::intel_gpu
