/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Intel display engine's part in sound
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "mmio.h"
#include "pipe.h"

#include <base/async.h>
#include <base/executor.h>
#include <cstdint>

namespace desktop::intel_gpu {

// What the display engine does for its monitors' sound, as i915's intel_audio.c does it (MIT). The
// codec that carries it is in the display engine and answers on the audio controller's link, whose
// driver sets it up (drivers/intelaudio); this gives it power, wakes it, tells it the core clock,
// and lets a lit pipe take what it sends. DC states are off for all of it.
class Audio {
public:
  // The slowest core clock a pipe with sound takes, twice the codec's 96 MHz.
  static constexpr uint32_t kSlowestClockKhz = 192'000;

  Audio(base::Executor &executor, const Mmio &mmio) : executor_(executor), mmio_(mmio) {}

  // The registers that go with the codec's power, as it is first needed.
  void power();
  // The signal that has the codec ask the controller's link to wake it, raised anew or taken away.
  // Always true.
  base::Async<bool> wake(bool on);

  // `pipe`, which is running and feeds a DisplayPort link, takes sound; and no longer, which it
  // must hear before it stops. Always true.
  base::Async<bool> start(Pipe &pipe);
  base::Async<bool> stop(Pipe &pipe);

  // Around a change of the core clock, by which the codec's time stamps are made.
  void clockChanging();
  void clockChanged(uint32_t khz);

private:
  base::Executor &executor_;
  const Mmio &mmio_;
};
} // namespace desktop::intel_gpu
