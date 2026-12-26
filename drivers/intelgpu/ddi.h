/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel DisplayPort links
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../displayport/dpcd.h"
#include "aux.h"
#include "phy.h"
#include "plan.h"
#include "registers.h"

#include <array>
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <string>

namespace desktop::intel_gpu {

// A port's DDI and the DisplayPort link it sends, from the pipe that drives it, as Linux's
// intel_ddi.c and intel_dp_link_training.c drive them on display 30: which port the pipe's
// transcoder feeds, the DDI's buffer, and training an 8b/10b link without repeaters. The port's PHY
// runs its PLL at the link's rate meanwhile.
class Ddi {
public:
  // `name` begins what the log says of the link, as "The panel" or "DP-1".
  Ddi(base::Executor &executor, const Mmio &mmio, const reg::Port &port, unsigned pipe,
      AuxChannel &aux, Phy &phy, std::string name)
      : executor_(executor), mmio_(mmio), port_(port), pipe_(pipe), aux_(aux), phy_(phy),
        name_(std::move(name)) {}

  // The transcoder clocked by the port's PHY and set to feed it `plan`'s stream, not yet on.
  void select(const Plan &plan);
  // TRANS_DDI_FUNC_CTL for `plan`, without its enable.
  uint32_t function(const Plan &plan) const;

  // The sink awake, for up to three tries a millisecond apart, as intel_dp_set_power asks it.
  base::Async<bool> wakeSink();

  // The buffer on and the link trained with the first pattern, then the fastest the sink takes, as
  // mtl_ddi_prepare_link_retrain and intel_dp_link_train_phy do, from the start once more where it
  // fails; then the stream's patterns.
  base::Async<dp::Training> start(const Plan &plan);

  // The buffer, die-to-die link and training off, and the transcoder's clock with them.
  void stop();
  // The buffer and die-to-die link alone, for a port another pipe's transcoder may have fed.
  void stopPort();

private:
  uint32_t of(uint32_t offset) const { return reg::onPipe(offset, pipe_); }
  void setPattern(const Plan &plan, uint32_t pattern);
  base::Async<dp::Training> train(const Plan &plan);

  base::Executor &executor_;
  const Mmio &mmio_;
  const reg::Port &port_;
  unsigned pipe_;
  AuxChannel &aux_;
  Phy &phy_;
  std::string name_;
};
} // namespace desktop::intel_gpu
