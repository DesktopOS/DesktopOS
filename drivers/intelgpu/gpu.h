/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GPU's GTs
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "gt.h"
#include "gt_setup.h"
#include "guc.h"
#include "interrupts.h"
#include "memory.h"
#include "submission.h"
#include "vm.h"

#include <array>
#include <base/device.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <memory>
#include <optional>
#include <vector>

namespace desktop::intel_gpu {

// The GPU beside the display: its two GTs, their GuCs, the memory they share and the interrupt
// they report through, brought up after the panel is lit so the screen never waits for them. G5
// in drivers/xps13-proposal.md; see drivers/intelgpu/README.md#the-gt for what runs so far.
class Gpu {
public:
  // `configuration` maps the function's configuration space, writable, for its message interrupt;
  // the pageset and reservation keep it mapped.
  Gpu(base::Executor &executor, const Mmio &mmio, base::Device access, base::Pageset configPages,
      base::Vmar configMapping, volatile uint8_t *configuration, uint16_t deviceId,
      uint8_t revision);

  // Brings the GTs up as far as the driver goes, logging each step and stopping at the first that
  // fails. Nothing the display does depends on it.
  base::Async<bool> start();

private:
  base::Async<bool> loadMinimal(Gt &gt, Guc &guc);
  base::Async<bool> loadFull(Gt &gt, Guc &guc);
  bool setUp(Gt &gt);
  bool readFacts(Gt &gt);
  void enableEngineInterrupts(Gt &gt);
  base::Async<bool> checkVm();
  void onInterrupt(const Interrupts::Source &source);

  base::Executor &executor_;
  const Mmio &mmio_;
  base::Device access_;
  base::Pageset configPages_;
  base::Vmar configMapping_;
  volatile uint8_t *configuration_;
  uint16_t deviceId_;
  uint8_t revision_;
  Ggtt ggtt_;
  Memory memory_;
  Interrupts interrupts_;
  bool interruptsStarted_ = false;
  Gt primary_;
  Gt media_;
  std::optional<GucFirmware> firmware_;
  std::unique_ptr<Buffer> image_;
  std::unique_ptr<Guc> primaryGuc_;
  std::unique_ptr<Guc> mediaGuc_;
  // What each GT reports of itself and what xe's rules set up from it: the primary GT's first.
  std::array<gt::Facts, 2> facts_;
  std::array<gt::Setup, 2> setups_;
  // Each GT's submission through its GuC, once its GuC runs fully.
  std::array<std::unique_ptr<Submission>, 2> submissions_;
  // The next VM's address space ID; xe hands them out from 1.
  uint32_t nextAsid_ = 1;
  // Each engine's hardware status page, which RING_HWS_PGA names.
  std::vector<std::unique_ptr<Buffer>> statusPages_;
  unsigned loggedEngineInterrupts_ = 0;
};
} // namespace desktop::intel_gpu
