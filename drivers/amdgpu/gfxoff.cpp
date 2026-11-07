/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU graphics power-off
 *   Desktop Drivers
 **********************************************************/
#include "gfxoff.h"

#include "smu.h"

#include <base/log.h>
#include <base/timer.h>
#include <chrono>

namespace desktop::amdgpu {
namespace {

// How long the engine must go untouched before it may be switched off again. amdgpu's
// GFX_OFF_DELAY_ENABLE.
constexpr uint64_t kIdle = 100000;

// How long to wait for the engine to report itself on after DisallowGfxOff. smu10_disable_gfx_off
// waits without limit, a millisecond at a time; this gives up and lets the access go ahead.
constexpr auto kWakeTimeout = std::chrono::milliseconds(100);

// After allowing it the first time, how long and how often to look for the engine off.
constexpr uint64_t kWatch = 10000000;
constexpr uint64_t kWatchPeriod = 100000;

// Wakes after which an engine never found off is reported.
constexpr uint64_t kWakesBeforeReport = 50;

uint64_t now() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count());
}
} // namespace

void Mmio::awakenGraphics() const { gfxOff_->awaken(); }

bool GfxOff::engineOn() const {
  return ((mmio_.read(kPwrMiscCntlStatus) & kPwrGfxOffStatusMask) >> kPwrGfxOffStatusShift) ==
         kPwrGfxOffStatusOn;
}

bool GfxOff::start() {
  // Held already: allowed once the last hold is released, from when the engine is idle.
  if (holds_) {
    started_ = true;
    allowed_ = false;
    lastAccess_ = now();
    return true;
  }

  Smu smu(mmio_);
  auto answer = smu.send(smu10::kAllowGfxOff);
  if (!answer.ok()) {
    base::logWarning("The SMU refused to let the graphics engine power off (%s, %x).",
                     Smu::describe(answer.response), answer.response);
    return false;
  }

  started_ = true;
  allowed_ = true;
  lastAccess_ = now();

  // Watched for a while, so the log says whether it works on this machine. The power status is
  // outside the graphics core, so reading it never wakes the engine.
  executor_.spawn(watch("it was first allowed", seenOff_));

  return true;
}

void GfxOff::awaken() {
  if (!started_) {
    return;
  }

  lastAccess_ = now();
  if (!allowed_) {
    return;
  }

  // Whether it had gone off, which is the only way to tell GFXOFF works once the engine is in use.
  if (!engineOn() && !seenOff_) {
    seenOff_ = true;
    base::logInfo("The graphics engine had powered off while idle (GFXOFF) and was woken for a "
                  "register access.");
  }

  // Disallowed first, so the engine cannot switch off between the check and the access.
  allowed_ = false;
  ++wakes_;
  if ((wakes_ == kWakesBeforeReport) && !seenOff_) {
    base::logInfo("The graphics engine was on every one of %llu times it was woken; GFXOFF is "
                  "allowed but has not been seen to switch it off.",
                  static_cast<unsigned long long>(wakes_));
  }
  Smu smu(mmio_);
  auto answer = smu.send(smu10::kDisallowGfxOff);
  if (!answer.ok()) {
    base::logError("The SMU refused to keep the graphics engine on (%s, %x).",
                   Smu::describe(answer.response), answer.response);
  }

  auto deadline = std::chrono::steady_clock::now() + kWakeTimeout;
  while (!engineOn()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      base::logError("The graphics engine did not come back on within %lld ms.",
                     static_cast<long long>(kWakeTimeout.count()));
      break;
    }
    asm volatile("pause");
  }

  if (!waiting_) {
    waiting_ = true;
    executor_.spawn(allowWhenIdle());
  }
}

void GfxOff::hold() {
  ++holds_;
  awaken();
}

void GfxOff::release() {
  if (!holds_ || --holds_) {
    return;
  }
  lastAccess_ = now();
  if (started_ && !waiting_) {
    waiting_ = true;
    executor_.spawn(allowWhenIdle());
  }
  // Once, so the log says whether the engine goes off again after a hold, such as the video
  // engine's.
  if (started_ && !watchedRelease_) {
    watchedRelease_ = true;
    executor_.spawn(watch("its last hold was released", seenOffAfterHold_));
  }
}

void GfxOff::suspend() {
  if (!started_) {
    return;
  }
  awaken();
  started_ = false;
}

void GfxOff::resume() {
  if (started_) {
    return;
  }
  started_ = true;
  allowed_ = false;
  // So the log says whether the engine goes off again after waking.
  seenOff_ = false;
  lastAccess_ = now();
  if (!waiting_) {
    waiting_ = true;
    executor_.spawn(allowWhenIdle());
  }
  executor_.spawn(watch("the device woke", seenOff_));
}

base::Task GfxOff::watch(const char *when, bool &seen) {
  auto timer = base::Timer::create();
  for (uint64_t waited = 0; waited < kWatch; waited += kWatchPeriod) {
    timer.setAfter(std::chrono::microseconds(kWatchPeriod));
    (void)co_await base::Awaitable(executor_, timer.handle());
    if (seen || !started_) {
      co_return;
    }
    if (allowed_ && !engineOn()) {
      seen = true;
      base::logInfo("The graphics engine powered off while idle (GFXOFF), %llu ms after %s.",
                    static_cast<unsigned long long>((waited + kWatchPeriod) / 1000), when);
      co_return;
    }
  }
  base::logInfo("The graphics engine was not seen off in the %llu s after %s (PWR_MISC_CNTL_STATUS "
                "%08x).",
                static_cast<unsigned long long>(kWatch / 1000000), when,
                mmio_.read(kPwrMiscCntlStatus));
}

base::Task GfxOff::allowWhenIdle() {
  auto timer = base::Timer::create();
  for (;;) {
    auto at = now();
    auto quiet = at - lastAccess_;
    if (quiet >= kIdle) {
      break;
    }
    timer.setAfter(std::chrono::microseconds(kIdle - quiet));
    (void)co_await base::Awaitable(executor_, timer.handle());
  }

  waiting_ = false;
  // Held, it is allowed again once the last hold is released.
  if (!started_ || holds_) {
    co_return;
  }
  Smu smu(mmio_);
  auto answer = smu.send(smu10::kAllowGfxOff);
  if (!answer.ok()) {
    base::logError("The SMU refused to let the graphics engine power off again (%s, %x).",
                   Smu::describe(answer.response), answer.response);
    co_return;
  }
  allowed_ = true;
}
} // namespace desktop::amdgpu
