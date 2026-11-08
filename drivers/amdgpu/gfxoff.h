/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU graphics power-off
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <base/async.h>
#include <base/executor.h>
#include <cstdint>

namespace desktop::amdgpu {

// GFXOFF: the SMU switching the whole graphics engine off while it is idle, as amdgpu's
// amdgpu_gfx_off_ctrl does through smu10_gfx_off_control. See drivers/amdgpu/README.md.
//
// While it is allowed, the engine's registers must not be touched, since one may be off. Mmio calls
// awaken() before every graphics-core access: that disallows it and waits for the engine to report
// itself on, so every path in the driver is covered without knowing which registers it uses. Once
// no graphics-core register has been touched for kIdle, it is allowed again. Work submitted
// through a doorbell wakes the engine in hardware and needs none of this.
//
// One executor thread runs the whole driver, so nothing here is locked.
class GfxOff {
public:
  GfxOff(base::Executor &executor, const Mmio &mmio) : executor_(executor), mmio_(mmio) {}

  // Allows it for the first time, once bring-up has stopped touching the engine. Returns false if
  // the SMU refused, in which case it stays disallowed and awaken() does nothing.
  bool start();

  // Before a graphics-core register access. Cheap when the engine is already being kept on.
  void awaken();

  // Keeps the engine on, however long it is idle, until as many release() calls, as amdgpu keeps
  // it on while the video engine runs on Raven (vcn_v1_0_set_pg_for_begin_use).
  void hold();
  void release();

  // Before a suspend: the engine kept on, and nothing more asked of the SMU until resume. Waking
  // leaves GFXOFF disallowed, as at power-up.
  void suspend();

  // Once the engine runs again after waking: allowed again once it has been idle for kIdle.
  void resume();

  // How often the engine was woken for a register access, and whether it has been seen off.
  uint64_t wakes() const { return wakes_; }
  bool seenOff() const { return seenOff_; }

  // Where things stand, for Gpu.powerReport. Reading it does not wake the engine.
  struct State {
    bool allowed;
    unsigned holds;
    bool engineOn;
  };
  State state() const { return {allowed_, holds_, engineOn()}; }

private:
  // Allows it again once kIdle has passed with no graphics-core access. One runs at a time.
  base::Task allowWhenIdle();
  // Looks for the engine off for a while after `when`, and logs whether it was seen off, setting
  // `seen` if it was. Ends early once `seen` is set.
  base::Task watch(const char *when, bool &seen);

  bool engineOn() const;

  base::Executor &executor_;
  const Mmio &mmio_;
  bool started_ = false;
  bool allowed_ = false;
  bool waiting_ = false;
  bool seenOff_ = false;
  // Whether the engine has been watched after a hold's release, and was seen off then.
  bool watchedRelease_ = false;
  bool seenOffAfterHold_ = false;
  unsigned holds_ = 0;
  uint64_t lastAccess_ = 0;
  uint64_t wakes_ = 0;
};
} // namespace desktop::amdgpu
