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
#include "guc.h"
#include "memory.h"

#include <base/device.h>
#include <base/executor.h>
#include <memory>
#include <optional>

namespace desktop::intel_gpu {

// The GPU beside the display: its two GTs, their GuCs and the memory they share, brought up after
// the panel is lit so the screen never waits for them. G5 in drivers/xps13-proposal.md; see
// drivers/intelgpu/README.md#the-gt for what runs so far.
class Gpu {
public:
  Gpu(base::Executor &executor, const Mmio &mmio, base::Device access, uint16_t deviceId,
      uint8_t revision);

  // Brings the GTs up as far as the driver goes, logging each step and stopping at the first that
  // fails. Nothing the display does depends on it.
  base::Async<bool> start();

private:
  base::Async<bool> startGt(Gt &gt, Guc &guc);

  base::Device access_;
  uint16_t deviceId_;
  uint8_t revision_;
  Ggtt ggtt_;
  Memory memory_;
  Gt primary_;
  Gt media_;
  std::optional<GucFirmware> firmware_;
  std::unique_ptr<Buffer> image_;
  std::unique_ptr<Guc> primaryGuc_;
  std::unique_ptr<Guc> mediaGuc_;
};
} // namespace desktop::intel_gpu
