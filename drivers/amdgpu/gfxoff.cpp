/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// After allowing it the first time, how long to wait before checking the engine went off.
constexpr uint64_t kFirstCheck = 50000;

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

  // Checked once, so the log says whether it works on this machine.
  executor_.spawn([](GfxOff &self) -> base::Task {
    auto timer = base::Timer::create();
    timer.set(kSystemCallTimerRelative, kFirstCheck);
    (void)co_await base::Awaitable(self.executor_, timer.handle());
    if (self.allowed_ && !self.engineOn()) {
      self.seenOff_ = true;
      base::logInfo("The graphics engine is powered off while idle (GFXOFF).");
    } else if (self.allowed_) {
      base::logInfo("The graphics engine was still on %llu ms after GFXOFF was allowed "
                    "(PWR_MISC_CNTL_STATUS %08x).",
                    static_cast<unsigned long long>(kFirstCheck / 1000),
                    self.mmio_.read(kPwrMiscCntlStatus));
    }
  }(*this));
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

base::Task GfxOff::allowWhenIdle() {
  auto timer = base::Timer::create();
  for (;;) {
    auto at = now();
    auto quiet = at - lastAccess_;
    if (quiet >= kIdle) {
      break;
    }
    timer.set(kSystemCallTimerRelative, kIdle - quiet);
    (void)co_await base::Awaitable(executor_, timer.handle());
  }

  waiting_ = false;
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
