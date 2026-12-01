/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Xe3 GTs
 *   Desktop Drivers
 **********************************************************/
#include "gt.h"

#include <base/clock.h>
#include <base/log.h>
#include <base/timer.h>

namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;

// XE_FORCE_WAKE_ACK_TIMEOUT_MS.
constexpr auto kForcewakeTimeout = 50ms;
// How long mcr_lock waits for the steering semaphore.
constexpr auto kSemaphoreTimeout = 10us;
} // namespace

Gt::Forcewake Gt::domain(unsigned bit) {
  static constexpr const char *kVdbox[] = {"VDBOX0", "VDBOX1", "VDBOX2", "VDBOX3",
                                           "VDBOX4", "VDBOX5", "VDBOX6", "VDBOX7"};
  static constexpr const char *kVebox[] = {"VEBOX0", "VEBOX1", "VEBOX2", "VEBOX3"};
  if (bit == 0) {
    return {gt::kForcewakeGt, gt::kForcewakeAckGt, "GT"};
  }
  if (bit == 1) {
    return {gt::kForcewakeRender, gt::kForcewakeAckRender, "render"};
  }
  if (bit < 10) {
    return {gt::forcewakeVdbox(bit - 2), gt::forcewakeAckVdbox(bit - 2), kVdbox[bit - 2]};
  }
  if (bit < 14) {
    return {gt::forcewakeVebox(bit - 10), gt::forcewakeAckVebox(bit - 10), kVebox[bit - 10]};
  }
  return {gt::kForcewakeGsc, gt::kForcewakeAckGsc, "GSC"};
}

bool Gt::wake(uint32_t domains) {
  uint32_t taken = 0;
  for (unsigned bit = 0; bit < references_.size(); ++bit) {
    if (!(domains & (1u << bit))) {
      continue;
    }
    if (references_[bit]++) {
      taken |= 1u << bit;
      continue;
    }
    auto forcewake = domain(bit);
    write(forcewake.request, gt::maskedEnable(gt::kForcewakeKernel));
    uint32_t ack = 0;
    if (!spin(forcewake.ack, gt::kForcewakeKernel, gt::kForcewakeKernel, kForcewakeTimeout, &ack) ||
        (ack == ~0u)) {
      base::logError("%s: forcewake domain %s did not wake (acknowledgment %08x).", name(),
                     forcewake.name, ack);
      references_[bit] = 0;
      write(forcewake.request, gt::maskedDisable(gt::kForcewakeKernel));
      release(taken);
      return false;
    }
    taken |= 1u << bit;
  }
  return true;
}

void Gt::release(uint32_t domains) {
  for (unsigned bit = 0; bit < references_.size(); ++bit) {
    if (!(domains & (1u << bit)) || !references_[bit] || --references_[bit]) {
      continue;
    }
    auto forcewake = domain(bit);
    write(forcewake.request, gt::maskedDisable(gt::kForcewakeKernel));
    uint32_t ack = 0;
    if (!spin(forcewake.ack, gt::kForcewakeKernel, 0, kForcewakeTimeout, &ack)) {
      base::logWarning("%s: forcewake domain %s did not sleep (acknowledgment %08x).", name(),
                       forcewake.name, ack);
    }
  }
}

void Gt::multicastWrite(uint32_t reg, uint32_t value) {
  // mcr_lock: the semaphore is held once a read returns 1. Like xe, go on without it after the
  // wait, saying so.
  if (!spin(gt::kSteerSemaphore, 1, 1, kSemaphoreTimeout)) {
    base::logWarning("%s: the steering semaphore was not free; writing %05x without it.", name(),
                     reg);
  }
  write(reg, value);
  write(gt::kSteerSemaphore, 1);
}

uint32_t Gt::unicastRead(uint32_t reg, uint8_t group, uint8_t instance) {
  if (!spin(gt::kSteerSemaphore, 1, 1, kSemaphoreTimeout)) {
    base::logWarning("%s: the steering semaphore was not free; reading %05x without it.", name(),
                     reg);
  }
  // rw_with_mcr_steering leaves the selector multicast for reads.
  write(gt::kMcrSelector, gt::mcrSteer(group, instance) | gt::kMcrMulticast);
  auto value = read(reg);
  write(gt::kSteerSemaphore, 1);
  return value;
}

void Gt::apply(const gt::Setting &setting) {
  uint32_t current = 0;
  if (setting.needsRead()) {
    current =
        setting.mcr ? unicastRead(setting.reg, setting.group, setting.instance) : read(setting.reg);
  }
  auto value = setting.value(current);
  if (setting.mcr) {
    multicastWrite(setting.reg, value);
  } else {
    write(setting.reg, value);
  }
}

void Gt::programPat() {
  for (unsigned index = 0; index < gt::kPat.size(); ++index) {
    if (media()) {
      write(gt::patIndex(index), gt::kPat[index]);
    } else {
      multicastWrite(gt::patIndex(index), gt::kPat[index]);
    }
  }
  if (media()) {
    write(gt::kPatAts, gt::kPatAtsValue);
  } else {
    multicastWrite(gt::kPatAts, gt::kPatAtsValue);
  }
}

void Gt::invalidateGgtt() {
  write(gt::kGucTlbInvalidateDescriptor1, gt::kGucTlbInvalidateGgtt);
  write(gt::kGucTlbInvalidateDescriptor0, gt::kGucTlbInvalidateValid);
}

base::Async<bool> Gt::sleep(std::chrono::microseconds time) {
  if (time.count() > 0) {
    auto timer = base::Timer::create();
    timer.setAfter(time);
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  co_return true;
}

base::Async<bool> Gt::poll(uint32_t reg, uint32_t mask, uint32_t value,
                           std::chrono::microseconds limit, std::chrono::microseconds period,
                           uint32_t *last) {
  if (spin(reg, mask, value, std::min<std::chrono::microseconds>(limit, 100us), last)) {
    co_return true;
  }
  auto deadline = base::MonotonicClock::now() + limit;
  while (true) {
    auto read = this->read(reg);
    if (last) {
      *last = read;
    }
    if ((read & mask) == value) {
      co_return true;
    }
    if (base::MonotonicClock::now() >= deadline) {
      co_return false;
    }
    co_await sleep(period);
  }
}
} // namespace desktop::intel_gpu
